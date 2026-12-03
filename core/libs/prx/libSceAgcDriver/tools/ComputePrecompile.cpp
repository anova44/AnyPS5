#include "prx/libSceAgcDriver/Execution/include/ComputePrewarm.hpp"
#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/ComputePrewarmManifest.hpp"
#include "ShaderCacheDirectory.hpp"
#include "ShaderDiskCache.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace Prewarm = AgcDriver::ComputePrewarm;
namespace Manifest = AgcDriver::Graphics::PrewarmManifest;

struct Options {
    std::optional<std::filesystem::path> cacheDirectory;
    std::vector<std::filesystem::path> environmentFiles;
    std::vector<std::filesystem::path> busyFiles;
    std::vector<std::filesystem::path> busyProcesses;
    std::optional<std::uint64_t> expectVersion;
    std::uint32_t workers = Prewarm::DefaultPrecompileWorkers();
    std::optional<std::uint64_t> reserveMebibytes;
    std::optional<std::uint64_t> untilPresent;
    std::uint32_t importVersions = 2;
    bool import = true;
    bool importOnly = false;
    bool list = false;
    bool json = false;
};

[[noreturn]] void Usage(const std::string& problem) {
    std::fprintf(stderr, "agc_compute_precompile: %s\nusage: agc_compute_precompile [--cache-dir DIR] [--env-file FILE]... [--busy-file FILE]... [--busy-process EXE]... [--expect-version HEX] [--workers N] [--reserve-mb M] [--until-present N] [--import-versions K] [--no-import] [--import-only] [--list [--json]]\n", problem.c_str());
    std::exit(2);
}

std::uint64_t Number(std::string_view text, int base, const char* what) {
    std::uint64_t value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value, base);
    if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) Usage(std::string(what) + " must be a whole number");
    return value;
}

void SetVariable(const std::string& name, const std::string& value) {
#ifdef _WIN32
    if (_putenv_s(name.c_str(), value.c_str()) != 0) throw std::runtime_error("cannot set " + name);
#else
    if (setenv(name.c_str(), value.c_str(), 1) != 0) throw std::runtime_error("cannot set " + name);
#endif
}

void SetPathVariable(const char* name, const std::filesystem::path& value) {
#ifdef _WIN32
    if (_wputenv_s(std::filesystem::path(name).wstring().c_str(), value.wstring().c_str()) != 0) throw std::runtime_error(std::string("cannot set ") + name);
#else
    if (setenv(name, value.c_str(), 1) != 0) throw std::runtime_error(std::string("cannot set ") + name);
#endif
}

void ApplyEnvironmentFile(const std::filesystem::path& path) {
    std::ifstream file(path);
    if (!file) throw std::runtime_error("cannot read " + path.string());
    std::string line;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line[first] == '#') continue;
        const auto equals = line.find('=', first);
        if (equals == std::string::npos) throw std::runtime_error(path.string() + ": a line is not NAME=VALUE: " + line);
        auto name = line.substr(first, equals - first);
        while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();
        if (name.empty()) throw std::runtime_error(path.string() + ": a line has no name: " + line);
        SetVariable(name, line.substr(equals + 1));
    }
}

Options Parse(int argc, char** argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        const auto value = [&]() -> std::string_view {
            if (index + 1 >= argc) Usage(std::string(argument) + " needs a value");
            return argv[++index];
        };
        if (argument == "--cache-dir") options.cacheDirectory = std::filesystem::path(value());
        else if (argument == "--env-file") options.environmentFiles.emplace_back(value());
        else if (argument == "--busy-file") options.busyFiles.emplace_back(value());
        else if (argument == "--busy-process") options.busyProcesses.emplace_back(value());
        else if (argument == "--expect-version") options.expectVersion = Number(value(), 16, "--expect-version");
        else if (argument == "--workers") options.workers = static_cast<std::uint32_t>(std::clamp<std::uint64_t>(Number(value(), 10, "--workers"), 1u, 64u));
        else if (argument == "--reserve-mb") options.reserveMebibytes = Number(value(), 10, "--reserve-mb");
        else if (argument == "--until-present") options.untilPresent = Number(value(), 10, "--until-present");
        else if (argument == "--import-versions") options.importVersions = static_cast<std::uint32_t>(std::min<std::uint64_t>(Number(value(), 10, "--import-versions"), 64u));
        else if (argument == "--no-import") options.import = false;
        else if (argument == "--import-only") options.importOnly = true;
        else if (argument == "--list") options.list = true;
        else if (argument == "--json") options.json = true;
        else Usage("unknown option " + std::string(argument));
    }
    if (options.json && !options.list) Usage("--json needs --list");
    if (options.importOnly && !options.import) Usage("--import-only and --no-import exclude each other");
    if (options.untilPresent.has_value() && !Manifest::PresentMilestone(*options.untilPresent)) Usage("--until-present must be 1, 10, 100 or a further power of ten, the presents the manifest records");
    if (options.untilPresent.has_value() && options.importOnly) Usage("--until-present needs a precompile, not --import-only");
    return options;
}

std::string Hex(std::uint64_t value) {
    char text[17];
    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(value));
    return text;
}

std::vector<std::filesystem::path> EarlierFolders(const std::filesystem::path& root, std::uint64_t current, std::uint32_t newest) {
    struct Folder {
        std::filesystem::path path;
        std::filesystem::file_time_type used;
    };
    std::vector<Folder> folders;
    std::error_code error;
    for (std::filesystem::directory_iterator item(root, error), end; !error && item != end; item.increment(error)) {
        const auto name = item->path().filename().string();
        std::error_code entryError;
        if (name.size() != 16u || name == Hex(current) || name.find_first_not_of("0123456789abcdef") != std::string::npos || !std::filesystem::exists(item->path() / "pipelines.journal", entryError)) continue;
        auto used = std::filesystem::last_write_time(item->path() / "last-used", entryError);
        if (entryError) used = std::filesystem::last_write_time(item->path(), entryError);
        folders.push_back({item->path(), used});
    }
    std::ranges::sort(folders, {}, &Folder::used);
    if (folders.size() > newest) folders.erase(folders.begin(), folders.end() - newest);
    std::vector<std::filesystem::path> paths;
    for (const auto& folder : folders) paths.push_back(folder.path);
    return paths;
}

class BusyCheck {
public:
    BusyCheck(std::vector<std::filesystem::path> files, std::vector<std::filesystem::path> processes) : files(std::move(files)), processes(std::move(processes)) {}

    std::optional<std::string> operator()() {
        std::lock_guard lock(mutex);
        const auto now = std::chrono::steady_clock::now();
        if (!reason.has_value() && (!checked.has_value() || now - *checked >= std::chrono::seconds(1))) {
            reason = Prewarm::BusyReason(files, processes);
            checked = now;
        }
        return reason;
    }

private:
    std::vector<std::filesystem::path> files;
    std::vector<std::filesystem::path> processes;
    std::mutex mutex;
    std::optional<std::chrono::steady_clock::time_point> checked;
    std::optional<std::string> reason;
};

void PrintCounters(const char* what, const Prewarm::Counters& counters) {
    std::printf("%s: %llu predicted, %llu built, %llu already present, %llu refused by specialization ids, %llu by binding shape, %llu by push constants, %llu by classes, %llu failed, memory held back %llu times, most running %llu, lowest free %llu MiB, lowest commit headroom %llu MiB\n", what, static_cast<unsigned long long>(counters.predicted), static_cast<unsigned long long>(counters.built), static_cast<unsigned long long>(counters.present), static_cast<unsigned long long>(counters.refusedIds), static_cast<unsigned long long>(counters.refusedShape), static_cast<unsigned long long>(counters.refusedPush), static_cast<unsigned long long>(counters.refusedClasses), static_cast<unsigned long long>(counters.failed), static_cast<unsigned long long>(counters.memoryHeld), static_cast<unsigned long long>(counters.peakRunning), static_cast<unsigned long long>(counters.lowestFreeBytes >> 20u), static_cast<unsigned long long>(counters.lowestCommitBytes >> 20u));
}

int Run(const Options& options) {
    const auto busy = [check = std::make_shared<BusyCheck>(options.busyFiles, options.busyProcesses)] { return (*check)(); };
    if (const auto reason = busy()) {
        std::fprintf(stderr, "agc_compute_precompile: not starting: %s\n", reason->c_str());
        return 3;
    }
    for (const auto& file : options.environmentFiles) ApplyEnvironmentFile(file);
    SetVariable("ANYPS5_NO_SHADER_CACHE", "0");
    if (options.cacheDirectory.has_value()) SetPathVariable("ANYPS5_SHADER_CACHE_DIR", *options.cacheDirectory);
    const auto root = ShaderRecompiler::ShaderCacheDirectory();
    if (root.empty()) throw std::runtime_error("the shader cache directory is not set");
    const auto version = ShaderRecompiler::ShaderDiskCache::SourceVersion();
    std::printf("shader cache %s, source version %s\n", root.string().c_str(), Hex(version).c_str());
    if (options.expectVersion.has_value() && *options.expectVersion != version) {
        std::fprintf(stderr, "agc_compute_precompile: this build and environment give source version %s, not %s; run it with the title's settings (--env-file)\n", Hex(version).c_str(), Hex(*options.expectVersion).c_str());
        return 4;
    }
    int status = 0;
    {
        AgcDriver::VulkanDevice device(AgcDriver::VulkanDevice::Precompile{});
        std::printf("device %s, driver %s\n", device.DeviceName().c_str(), device.DriverInfo().c_str());
        if (options.import) {
            const auto target32 = device.ComputeTarget(32u);
            const auto target64 = device.ComputeTarget(64u);
            for (const auto& folder : EarlierFolders(root, version, options.importVersions)) {
                if (const auto reason = busy()) {
                    std::fprintf(stderr, "agc_compute_precompile: stopped before importing %s: %s\n", folder.filename().string().c_str(), reason->c_str());
                    status = 3;
                    break;
                }
                const auto started = std::chrono::steady_clock::now();
                const auto summary = Prewarm::ImportVersionFolder(folder, Manifest::DefaultPath(), &target32, &target64);
                if (!summary.has_value()) {
                    std::printf("import %s: no readable journal of this build's format\n", folder.filename().string().c_str());
                    continue;
                }
                if (summary->inManifest) {
                    std::printf("import %s: %llu journaled compute pipelines, already in the manifest, in %.1f s\n", folder.filename().string().c_str(), static_cast<unsigned long long>(summary->journalPipelines), std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
                    continue;
                }
                std::printf("import %s: %llu journaled compute pipelines, %llu linked, %llu pipeline records, %llu program requests, %llu programs not rebuilt (%llu specialized and %llu compute variant entries), %llu versions used later kept newer, in %.1f s\n", folder.filename().string().c_str(), static_cast<unsigned long long>(summary->journalPipelines), static_cast<unsigned long long>(summary->linkedPipelines), static_cast<unsigned long long>(summary->pipelineRecords), static_cast<unsigned long long>(summary->programRecords), static_cast<unsigned long long>(summary->programsUnparsed), static_cast<unsigned long long>(summary->specializedEntries), static_cast<unsigned long long>(summary->variantEntries), static_cast<unsigned long long>(summary->laterVersions), std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
            }
        }
        if (!options.importOnly && status == 0) {
            Prewarm::PrecompileOptions precompile;
            precompile.workers = options.workers;
            precompile.listOnly = options.list;
            precompile.untilPresent = options.untilPresent;
            precompile.busy = busy;
            if (options.reserveMebibytes.has_value()) precompile.reserveBytes = *options.reserveMebibytes << 20u;
            const auto started = std::chrono::steady_clock::now();
            const auto summary = Prewarm::Precompile(device, precompile);
            if (!options.json && options.untilPresent.has_value()) {
                if (!summary.stop.has_value()) std::printf("until present %llu: the manifest holds no earlier source version\n", static_cast<unsigned long long>(*options.untilPresent));
                else if (summary.stop->sequence.has_value()) std::printf("until present %llu: source version %s had first used its pipelines up to sequence %llu by then; %llu predicted pipelines left out\n", static_cast<unsigned long long>(*options.untilPresent), Hex(summary.stop->sourceVersion).c_str(), static_cast<unsigned long long>(*summary.stop->sequence), static_cast<unsigned long long>(summary.leftOut));
                else std::printf("until present %llu: source version %s recorded no such present, so all of its pipelines are kept; %llu predicted pipelines of other versions left out\n", static_cast<unsigned long long>(*options.untilPresent), Hex(summary.stop->sourceVersion).c_str(), static_cast<unsigned long long>(summary.leftOut));
            }
            if (options.json) {
                std::printf("{\"sourceVersion\":\"%s\",\"programs\":%llu,\"predictions\":%llu,\"leftOut\":%llu}\n", Hex(version).c_str(), static_cast<unsigned long long>(summary.programs), static_cast<unsigned long long>(summary.predictions), static_cast<unsigned long long>(summary.leftOut));
            } else if (options.list) {
                std::printf("%llu programs with a request predict %llu compute pipelines\n", static_cast<unsigned long long>(summary.programs), static_cast<unsigned long long>(summary.predictions));
            } else {
                std::printf("%llu programs prepared, %llu failed, %llu made for another target; %.1f s\n", static_cast<unsigned long long>(summary.programsPrepared), static_cast<unsigned long long>(summary.programsFailed), static_cast<unsigned long long>(summary.programsOtherTarget), std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
                PrintCounters("pipelines", summary.counters);
                if (const auto binaries = device.PipelineBinaryTotals()) std::printf("pipeline binaries: %llu made from stored binaries, %llu appended (%.1f MiB), %llu not stored, %llu left to the pipeline cache, %llu write failures; %llu pipelines, %.1f MiB in the pack\n", static_cast<unsigned long long>(binaries->hits), static_cast<unsigned long long>(binaries->appended), static_cast<double>(binaries->appendedBytes) / 1048576.0, static_cast<unsigned long long>(binaries->unstored), static_cast<unsigned long long>(binaries->cached), static_cast<unsigned long long>(binaries->writeFailures), static_cast<unsigned long long>(binaries->records), static_cast<double>(binaries->packBytes) / 1048576.0);
                if (summary.programsFailed != 0u || summary.counters.failed != 0u) status = 1;
            }
            if (summary.busy.has_value()) {
                std::fprintf(stderr, "agc_compute_precompile: stopped: %s; %llu predicted pipelines built\n", summary.busy->c_str(), static_cast<unsigned long long>(summary.counters.built));
                status = 3;
            }
        }
    }
    ShaderRecompiler::ShaderDiskCache::Flush();
    ShaderRecompiler::ShaderDiskCache::Shutdown();
    Prewarm::Flush();
    return status;
}

}

int main(int argc, char** argv) {
    int status = 1;
    try {
        status = Run(Parse(argc, argv));
    } catch (const std::exception& error) {
        std::fprintf(stderr, "agc_compute_precompile: %s\n", error.what());
    }
    try {
        Prewarm::StopDiagnosticOutput();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "agc_compute_precompile: %s\n", error.what());
        if (status == 0) status = 1;
    }
    return status;
}
