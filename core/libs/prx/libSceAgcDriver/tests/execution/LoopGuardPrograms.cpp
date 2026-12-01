#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/BdaResources.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Draw.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "prx/libc/include/GuestArena.hpp"
#include "prx/libc/include/GuestWriteWatch.hpp"
#include "Recompiler.hpp"
#include "ShaderDiskCache.hpp"
#include "VulkanTestDevice.hpp"
#include "ExecutionHelpers.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace AgcDriver {

struct VulkanDeviceTestAccess {
    static Graphics::Context ContextOf(const VulkanDevice& device) { return device.graphicsContext(); }
};

}

namespace {

using AgcDriver::Graphics::Require;
using ShaderRecompiler::ShaderStage;

constexpr std::uint64_t ListedAddress = 0x5a9e00u;
constexpr std::uint64_t UnlistedAddress = 0x5a9f00u;
constexpr std::uint64_t OverwriteAddress = 0x5aa000u;
constexpr std::uint32_t Overwritten = 0x0bad0badu;
constexpr std::uint32_t Threads = 32;
constexpr std::uint32_t Bound = 0x40000u;
constexpr std::uint32_t MarkerExit = 2u;
constexpr std::uint32_t BoundExit = 3u;
constexpr std::size_t BlockBytes = 65536;

alignas(256) constexpr std::array<std::uint32_t, 25> MarkerLoopCode{
    0x7e000280, 0xbe840380, 0xe0305000, 0x80000100, 0xbf8c3f70, 0x7d840280, 0xbf86000b, 0x80048104,
    0xbf0aff04, Bound, 0xbf85fff7, 0x7e020283, 0x7e040204, 0xe0701004, 0x80000100, 0xe0701008,
    0x80000200, 0xbf810000, 0x7e020282, 0x7e040204, 0xe0701004, 0x80000100, 0xe0701008, 0x80000200,
    0xbf810000,
};

alignas(256) constexpr std::array<std::uint32_t, 8> OverwriteCode{
    0x7e000280, 0x7e0202ff, Overwritten, 0xe0701004, 0x80000100, 0xe0701008, 0x80000100, 0xbf810000,
};

alignas(256) std::array<std::uint32_t, 4> Words{};

class GuestBlock {
public:
    GuestBlock() : block(static_cast<std::uint32_t*>(::operator new(BlockBytes, std::align_val_t{BlockBytes}))) {
        std::memset(block, 0, BlockBytes);
        auto* mutation = GuestAllocations::GuestAllocationsBegin_nid_postfix();
        GuestAllocations::GuestAllocationsAdd_nid_postfix(mutation, block, BlockBytes, true, true, true);
        GuestAllocations::GuestAllocationsEnd_nid_postfix(mutation);
    }
    ~GuestBlock() {
        auto* mutation = GuestAllocations::GuestAllocationsBegin_nid_postfix();
        GuestAllocations::GuestAllocationsRemove_nid_postfix(mutation, block);
        GuestAllocations::GuestAllocationsEnd_nid_postfix(mutation);
        ::operator delete(block, std::align_val_t{BlockBytes});
    }
    GuestBlock(const GuestBlock&) = delete;
    GuestBlock& operator=(const GuestBlock&) = delete;
    std::uint32_t* Data() const { return block; }

private:
    std::uint32_t* block;
};

ShaderRecompiler::RecompileRequest Request(const AgcDriver::VulkanDevice& device, std::uint64_t address, std::span<const std::uint32_t> code, const std::array<ShaderRecompiler::MemoryRegion, 1>& memory, const std::vector<std::uint32_t>& userData) {
    const ShaderRecompiler::ShaderComputeStageInfo compute{{Threads, 1, 1}, 0, {false, false, false}, false, 1};
    ShaderRecompiler::RecompileRequest request{
        {ShaderStage::Compute, address, code, 0, {}},
        {32, 0, userData, compute, std::nullopt, std::nullopt, memory},
        device.Target(),
        {0, 0, 0, 128}
    };
    request.useCache = false;
    return request;
}

struct Program {
    ShaderRecompiler::RecompileResult result;
    std::vector<std::byte> key;
};

Program Compile(const AgcDriver::VulkanDevice& device, std::uint64_t address, std::span<const std::uint32_t> code = MarkerLoopCode, const void* buffer = Words.data(), std::uint32_t bufferBytes = static_cast<std::uint32_t>(sizeof(Words))) {
    const std::array<ShaderRecompiler::MemoryRegion, 1> memory{{{address, std::as_bytes(code)}}};
    const auto descriptor = BufferDescriptor(buffer, bufferBytes);
    const std::vector<std::uint32_t> userData(descriptor.begin(), descriptor.end());
    const auto request = Request(device, address, code, memory, userData);
    Program program{ShaderRecompiler::Recompile(request), {}};
    ShaderRecompiler::ShaderDiskCache::BuildKey(request, device.Target().subgroupSize, program.key);
    return program;
}

bool HasFaultBuffer(const ShaderRecompiler::RecompileResult& result) {
    return std::ranges::any_of(result.bindings, [](const ShaderRecompiler::DescriptorBinding& binding) { return binding.role == ShaderRecompiler::DescriptorRole::FaultBuffer; });
}

void Write(const std::filesystem::path& path, std::span<const std::byte> bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    Require(file.good(), "loop guard programs: cannot write " + path.string());
}

void Dump(const AgcDriver::VulkanDevice& device, const std::filesystem::path& directory) {
    for (const auto& [name, address] : {std::pair<const char*, std::uint64_t>{"listed", ListedAddress}, {"unlisted", UnlistedAddress}}) {
        const auto program = Compile(device, address);
        const auto words = program.result.spirv.Words();
        Write(directory / (std::string(name) + ".spv"), std::as_bytes(std::span(words.data(), words.size())));
        Write(directory / (std::string(name) + ".key"), program.key);
    }
}

constexpr std::size_t Unit = 65536;
constexpr std::size_t InPlaceOffset = 0;
constexpr std::uint32_t InPlaceBytes = 8192;
constexpr std::size_t StagedOffset = 32768;
constexpr std::uint32_t StagedBytes = 32768;
constexpr unsigned DumpedTrips = 8;

class Block {
public:
    Block() {
#ifdef _WIN32
        data = static_cast<std::byte*>(GuestArena::GuestArenaAllocate_nid_postfix(Unit, Unit));
        Require(data != nullptr, "cannot reserve loop guard dump test memory");
        GuestArena::GuestArenaCommit_nid_postfix(data, Unit, PAGE_READWRITE, Unit);
#else
        void* raw = mmap(nullptr, 2 * Unit, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        Require(raw != MAP_FAILED, "cannot map loop guard dump test memory");
        const auto begin = reinterpret_cast<std::uintptr_t>(raw);
        const auto aligned = (begin + Unit - 1) & ~(static_cast<std::uintptr_t>(Unit) - 1);
        if (aligned != begin) munmap(raw, aligned - begin);
        if (aligned + Unit != begin + 2 * Unit) munmap(reinterpret_cast<void*>(aligned + Unit), begin + Unit - aligned);
        data = reinterpret_cast<std::byte*>(aligned);
        GuestWriteWatch::GuestWriteWatchRegister_nid_postfix(data, Unit);
#endif
        std::fill_n(data, Unit, std::byte{0});
        GuestAllocations::Mutation().Add(data, Unit, true, true, true);
    }
    ~Block() {
        GuestAllocations::Mutation().Remove(data);
#ifdef _WIN32
        GuestArena::GuestArenaReset_nid_postfix(data, Unit);
        GuestArena::GuestArenaRelease_nid_postfix(data, Unit);
#else
        munmap(data, Unit);
        GuestWriteWatch::GuestWriteWatchUnregister_nid_postfix(data, Unit);
#endif
    }
    Block(const Block&) = delete;
    Block& operator=(const Block&) = delete;
    std::byte* Pointer(std::size_t offset) const { return data + offset; }

private:
    std::byte* data = nullptr;
};

std::string ReadText(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    Require(file.good(), "loop guard dump: cannot read " + path.string());
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

std::vector<std::byte> ReadBytes(const std::filesystem::path& path) {
    const auto text = ReadText(path);
    std::vector<std::byte> bytes(text.size());
    std::memcpy(bytes.data(), text.data(), text.size());
    return bytes;
}

std::vector<std::filesystem::path> DumpFilesIn(const std::filesystem::path& directory) {
    std::vector<std::filesystem::path> files;
    std::error_code error;
    if (!std::filesystem::is_directory(directory, error)) return files;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        if (entry.is_regular_file() && entry.path().filename().string().starts_with("loop-guard-")) files.push_back(entry.path());
    }
    return files;
}

std::vector<std::filesystem::path> DumpIndexes(const std::filesystem::path& directory) {
    std::vector<std::filesystem::path> indexes;
    for (const auto& file : DumpFilesIn(directory)) {
        if (file.extension() == ".txt") indexes.push_back(file);
    }
    return indexes;
}

std::filesystem::path DumpIndex(const std::filesystem::path& directory, unsigned trip) {
    const auto suffix = "-" + std::to_string(trip) + ".txt";
    for (const auto& index : DumpIndexes(directory)) {
        if (index.filename().string().ends_with(suffix)) return index;
    }
    Require(false, "loop guard dump: no index file for trip " + std::to_string(trip));
    return {};
}

std::string IndexField(const std::string& index, std::string_view name) {
    const auto at = index.find(name);
    Require(at != std::string::npos, "loop guard dump: the index has no '" + std::string(name) + "'");
    const auto begin = at + name.size();
    return index.substr(begin, index.find_first_of(";\n", begin) - begin);
}

void CheckDump(const std::filesystem::path& directory, unsigned trip, std::span<const std::byte> gpu, std::span<const std::byte> memory, std::uint64_t address, std::uint32_t bytes, std::string_view binding, std::string_view copyBack, std::string_view difference) {
    const auto path = DumpIndex(directory, trip);
    const auto index = ReadText(path);
    std::printf("loop guard dump index %s:\n%s", path.filename().string().c_str(), index.c_str());
    char element[160];
    std::snprintf(element, sizeof(element), "element 0: guest 0x%llx, size 0x%x, stride 0, written, copied 0x%zx; ", static_cast<unsigned long long>(address), bytes, gpu.size());
    Require(index.find("program 0x5a9e00\n") != std::string::npos && index.find("groups 1x1x1\n") != std::string::npos && index.find("indirect none\n") != std::string::npos && index.find("elements 1\n") != std::string::npos, "loop guard dump: the index does not name the program, its group counts, the indirect address and the element count");
    Require(index.find(element) != std::string::npos, "loop guard dump: the index does not describe the element as bound (" + std::string(element) + ")");
    Require(IndexField(index, "bound: ").starts_with(binding), "loop guard dump: the index names another binding path than '" + std::string(binding) + "'");
    if (copyBack.empty()) Require(index.find("; copy-back") == std::string::npos, "loop guard dump: the index names a copy-back for an element that has none");
    else Require(IndexField(index, "; copy-back: ") == copyBack, "loop guard dump: the index names another copy-back than '" + std::string(copyBack) + "'");
    Require(IndexField(index, "first difference: ").starts_with(difference), "loop guard dump: the index names another first difference than '" + std::string(difference) + "'");
    const auto gpuFile = ReadBytes(directory / IndexField(index, "; gpu "));
    const auto memoryFile = ReadBytes(directory / IndexField(index, "; memory "));
    Require(std::ranges::equal(gpuFile, gpu), "loop guard dump: the GPU view file differs from the buffer the dispatch left");
    Require(std::ranges::equal(memoryFile, memory), "loop guard dump: the memory file differs from guest memory at the fault check");
}

void Trip(AgcDriver::VulkanDevice& device, const ShaderRecompiler::RecompileResult& result) {
    device.Dispatch(result, 1, 1, 1, {}, ListedAddress);
    device.WaitIdle();
    Require(AgcDriver::Graphics::LoopGuardTripped(), "a listed program whose loop never met its marker did not report the loop guard");
}

int DumpFiles(AgcDriver::VulkanDevice& device) {
    const char* directorySetting = std::getenv("APS5_LOOP_GUARD_DUMP_DIR");
    const char* kibSetting = std::getenv("APS5_LOOP_GUARD_DUMP_KIB");
    Require(directorySetting != nullptr && *directorySetting != '\0' && kibSetting != nullptr, "the loop guard dump test needs APS5_LOOP_GUARD_DUMP_DIR and APS5_LOOP_GUARD_DUMP_KIB");
    const std::filesystem::path directory(directorySetting);
    const std::size_t bound = static_cast<std::size_t>(std::strtoull(kibSetting, nullptr, 10)) << 10u;
    Require(bound > sizeof(Words) && bound < InPlaceBytes, "the loop guard dump test needs a bound between the small and the in-place element");
    if (AgcDriver::VulkanDeviceTestAccess::ContextOf(device).hostImportAlignment == 0) {
        std::puts("skipped, host imports are unavailable");
        return VulkanTestSkipped;
    }
    for (const auto& file : DumpFilesIn(directory)) std::filesystem::remove(file);
    std::error_code removed;
    std::filesystem::remove(directory, removed);
    Block block;
    for (std::size_t word = 0; word < Unit / 4; ++word) {
        const std::uint32_t value = 0xa5000000u | static_cast<std::uint32_t>(word);
        std::memcpy(block.Pointer(word * 4), &value, sizeof(value));
    }
    std::memset(block.Pointer(InPlaceOffset), 0, 4);
    std::memset(block.Pointer(StagedOffset), 0, 4);
    const auto copied = Compile(device, ListedAddress);
    Words = {0u, 0x11111111u, 0x22222222u, 0x33333333u};
    const auto before = std::as_bytes(std::span(Words));
    const std::vector<std::byte> written(before.begin(), before.end());
    Trip(device, copied.result);
    CheckDump(directory, 1, std::as_bytes(std::span(Words)), written, reinterpret_cast<std::uintptr_t>(Words.data()), sizeof(Words), "CPU copy of guest memory, written back by the CPU after the batch", "", "+0x4");
    Require(Words[1] != 0x11111111u && Words[3] == 0x33333333u, "the CPU-copied element did not get the dispatch's stores after its write-back");
    const auto inPlace = Compile(device, ListedAddress, MarkerLoopCode, block.Pointer(InPlaceOffset), InPlaceBytes);
    Trip(device, inPlace.result);
    const std::span<const std::byte> inPlaceBytes(block.Pointer(InPlaceOffset), bound);
    CheckDump(directory, 2, inPlaceBytes, inPlaceBytes, reinterpret_cast<std::uintptr_t>(block.Pointer(InPlaceOffset)), InPlaceBytes, "in place from host import", "", "identical");
    const auto staged = Compile(device, ListedAddress, MarkerLoopCode, block.Pointer(StagedOffset), StagedBytes);
    Trip(device, staged.result);
    const std::span<const std::byte> stagedBytes(block.Pointer(StagedOffset), bound);
    CheckDump(directory, 3, stagedBytes, stagedBytes, reinterpret_cast<std::uintptr_t>(block.Pointer(StagedOffset)), StagedBytes, "staged device-local copy, copied in from the import, copy-back pending, region ", "changed bytes", "identical");
    std::uint32_t stagedExit = 0;
    std::memcpy(&stagedExit, block.Pointer(StagedOffset + 4), sizeof(stagedExit));
    Require(stagedExit == MarkerExit || stagedExit == BoundExit, "the staged element's copy-back did not land the dispatch's exit code");
    const auto writer = Compile(device, OverwriteAddress, OverwriteCode, block.Pointer(InPlaceOffset), InPlaceBytes);
    device.Dispatch(writer.result, 1, 1, 1, {}, OverwriteAddress);
    Trip(device, inPlace.result);
    const auto noted = ReadText(DumpIndex(directory, 4));
    std::printf("loop guard dump index after a writer:\n%s", noted.c_str());
    unsigned long long note = 0;
    unsigned long long noteBatch = 0;
    unsigned long long dispatchBatch = 0;
    const auto noteText = IndexField(noted, "; newest GPU write note ");
    Require(std::sscanf(noteText.c_str(), "%llu in batch %llu (dispatch batch %llu)", &note, &noteBatch, &dispatchBatch) == 3 && note != 0, "loop guard dump: the index does not name the pending GPU write note of the dispatch that wrote the element just before");
    Require(noteBatch == dispatchBatch && noted.find("\nbatch " + std::to_string(dispatchBatch) + "\n") != std::string::npos, "loop guard dump: the write note of the dispatch recorded just before in the same batch names batch " + std::to_string(noteBatch) + ", the dispatch batch " + std::to_string(dispatchBatch));
    const GuestBlock arguments;
    const std::array<std::uint32_t, 3> groups{2, 1, 1};
    std::memcpy(arguments.Data(), groups.data(), sizeof(groups));
    const auto cpuReason = device.DispatchIndirect(inPlace.result, reinterpret_cast<std::uintptr_t>(arguments.Data()), {}, ListedAddress).cpuReason;
    device.WaitIdle();
    Require(AgcDriver::Graphics::LoopGuardTripped(), "an indirect dispatch of a listed program whose loop never met its marker did not report the loop guard");
    const auto indirect = ReadText(DumpIndex(directory, 5));
    std::printf("loop guard dump index of an indirect dispatch (cpuReason %d):\n%s", cpuReason, indirect.c_str());
    char indirectLine[64];
    std::snprintf(indirectLine, sizeof(indirectLine), "\nindirect 0x%llx\n", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(arguments.Data())));
    if (cpuReason == 0) Require(indirect.find(indirectLine) != std::string::npos && indirect.find("\ngroups 2x1x1 (as the dispatch read them)\n") != std::string::npos, "loop guard dump: the index of a GPU-read indirect dispatch does not name its argument address and the group counts it read");
    else Require(indirect.find("\ngroups 2x1x1") != std::string::npos, "loop guard dump: the index of an indirect dispatch read on the CPU does not name its group counts");
    for (unsigned trip = 6; trip <= DumpedTrips + 2; ++trip) Trip(device, inPlace.result);
    Require(DumpIndexes(directory).size() == DumpedTrips, "loop guard dump: " + std::to_string(DumpIndexes(directory).size()) + " index files after " + std::to_string(DumpedTrips + 2) + " trips, expected the bound of " + std::to_string(DumpedTrips));
    const auto files = DumpFilesIn(directory).size();
    Require(files == DumpedTrips * 3, "loop guard dump: " + std::to_string(files) + " files for " + std::to_string(DumpedTrips) + " dumped trips of one element each, expected an index, a GPU view and a memory copy per trip");
    std::puts("loop guard dump files tests passed");
    return 0;
}

void Run(AgcDriver::VulkanDevice& device, const ShaderRecompiler::RecompileResult& result, std::uint64_t address, bool marker, const std::uint32_t* arguments = nullptr) {
    Words = {marker ? 1u : 0u, 0u, 0u, 0u};
    int cpuReason = 0;
    if (arguments != nullptr) cpuReason = device.DispatchIndirect(result, reinterpret_cast<std::uintptr_t>(arguments), {}, address).cpuReason;
    else device.Dispatch(result, 1, 1, 1, {}, address);
    device.WaitIdle();
    std::printf("program 0x%llx, marker %u, %s: exit %u after %u iterations\n", static_cast<unsigned long long>(address), Words[0], arguments == nullptr ? "direct" : cpuReason == 0 ? "indirect, arguments read by the GPU" : "indirect, arguments read by the CPU", Words[1], Words[2]);
}

}

int main(int argc, char** argv) {
    try {
        const auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        if (argc == 3 && std::string_view(argv[1]) == "--dump") {
            Dump(*device, argv[2]);
            std::puts("loop guard programs dump written");
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--dump-files") return DumpFiles(*device);
        const auto strayDumps = DumpFilesIn(std::filesystem::current_path()).size();
        const char* listedPrograms = std::getenv("APS5_LOOP_GUARD_PROGRAMS");
        const bool listed = listedPrograms != nullptr && *listedPrograms != '\0';
        const auto guarded = Compile(*device, ListedAddress);
        const auto plain = Compile(*device, UnlistedAddress);
        Require(plain.result.loopGuarded == false && !HasFaultBuffer(plain.result), "a program that APS5_LOOP_GUARD_PROGRAMS does not list got the loop guard or a fault buffer");
        Require(guarded.result.loopGuarded == listed && HasFaultBuffer(guarded.result) == listed, "a program listed in APS5_LOOP_GUARD_PROGRAMS did not get the loop guard and its fault buffer, or an unlisted one did");
        Require(listed == (guarded.key != plain.key), "the shader disk cache keys of two programs with the same code differ although neither is listed, or agree although one is");
        Run(*device, plain.result, UnlistedAddress, true);
        Require(Words[1] == MarkerExit && Words[2] == 0u, "an unlisted program did not leave its loop at the marker");
        Run(*device, guarded.result, ListedAddress, true);
        Require(Words[1] == MarkerExit && Words[2] == 0u, "a listed program did not leave its loop at the marker");
        Require(!AgcDriver::Graphics::LoopGuardTripped(), "the loop guard tripped in a loop that left at its marker");
        if (listed) {
            const GuestBlock arguments;
            const std::array<std::uint32_t, 3> groups{2, 1, 1};
            std::memcpy(arguments.Data(), groups.data(), sizeof(groups));
            for (const bool indirect : {false, true}) {
                Run(*device, guarded.result, ListedAddress, false, indirect ? arguments.Data() : nullptr);
                Require(AgcDriver::Graphics::LoopGuardTripped(), "a listed program whose loop never met its marker did not report the loop guard");
                Require((Words[1] == MarkerExit || Words[1] == BoundExit) && Words[2] != 0u && Words[2] < Bound / 16u, "the loop guard did not end a listed program's loop long before its own bound");
            }
            const auto overwrite = Compile(*device, OverwriteAddress, OverwriteCode);
            Require(!overwrite.result.loopGuarded, "a program APS5_LOOP_GUARD_PROGRAMS does not list got the loop guard");
            Words = {0u, 0u, 0u, 0u};
            device->Dispatch(guarded.result, 3, 1, 1, {}, ListedAddress);
            device->Dispatch(overwrite.result, 1, 1, 1, {}, OverwriteAddress);
            device->WaitIdle();
            Require(Words[1] == Overwritten && Words[2] == Overwritten, "a dispatch recorded after a listed one did not overwrite the listed one's buffer");
            std::printf("program 0x%llx overwrote the buffer of program 0x%llx after its 3x1x1 dispatch: exit %08x, iterations %08x\n", static_cast<unsigned long long>(OverwriteAddress), static_cast<unsigned long long>(ListedAddress), Words[1], Words[2]);
        }
        const char* dumpDirectory = std::getenv("APS5_LOOP_GUARD_DUMP_DIR");
        Require((dumpDirectory != nullptr && *dumpDirectory != '\0') || DumpFilesIn(std::filesystem::current_path()).size() == strayDumps, "loop guard files were written although APS5_LOOP_GUARD_DUMP_DIR is unset");
        std::puts("loop guard programs tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
