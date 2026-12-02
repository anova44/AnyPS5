#include "prx/libSceAgcDriver/Execution/include/Driver.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "SceShaders.hpp"
#include "VulkanTestDevice.hpp"
#include "ExecutionHelpers.hpp"
#include "tests/TemporaryFile.hpp"
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace {

constexpr std::uint32_t Lanes = 32;
constexpr std::uint32_t Untouched = 0xcafebabeu;
constexpr std::uint32_t SetValue = 0xa0a0a0a0u;
constexpr std::uint32_t PairValue = 0xb1b1b1b1u;
constexpr std::uint32_t ChangedPairValue = 0xc2c2c2c2u;
constexpr std::uint32_t RangeValue = 0xd3d3d3d3u;
constexpr std::uint32_t RangeEight = 0x88u;
constexpr std::uint32_t SegmentValue = 0xe4e4e4e4u;
constexpr std::uint32_t UnlistedEight = 0x5eu;

alignas(256) constexpr std::array<std::uint32_t, 5> StoreNine{0x34020082u, 0x7e040209u, 0xe0701000u, 0x80010201u, 0xbf810000u};
alignas(256) constexpr std::array<std::uint32_t, 5> StoreEight{0x34020082u, 0x7e040208u, 0xe0701000u, 0x80010201u, 0xbf810000u};
alignas(256) std::array<std::uint32_t, Lanes> Output{};
alignas(16) std::array<std::uint32_t, 64> Table{};
alignas(16) std::array<std::uint32_t, 2> Pairs{};
alignas(16) std::array<std::uint32_t, 2> Range{};
alignas(8) std::uint32_t Gate = 0;

void Require(bool condition, const std::string& what) {
    if (!condition) throw std::runtime_error("dispatch data trace: " + what);
}

std::string HexAddress(const void* pointer) {
    char text[32];
    std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(pointer)));
    return text;
}

std::string Word(std::uint32_t value) {
    char text[16];
    std::snprintf(text, sizeof(text), "%08x", value);
    return text;
}

std::uint32_t Low(const void* pointer) { return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(pointer)); }
std::uint32_t High(const void* pointer) { return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(pointer) >> 32u); }

class StderrCapture {
public:
    StderrCapture() {
        std::fflush(stderr);
        file = TemporaryFile::Open();
        Require(file != nullptr, "cannot open a temporary file for stderr");
#ifdef _WIN32
        saved = _dup(_fileno(stderr));
        _dup2(_fileno(file), _fileno(stderr));
#else
        saved = dup(fileno(stderr));
        dup2(fileno(file), fileno(stderr));
#endif
    }
    std::string Finish() {
        std::fflush(stderr);
#ifdef _WIN32
        _dup2(saved, _fileno(stderr));
        _close(saved);
#else
        dup2(saved, fileno(stderr));
        close(saved);
#endif
        std::rewind(file);
        std::string text;
        char buffer[4096];
        for (std::size_t read = 0; (read = std::fread(buffer, 1, sizeof(buffer), file)) != 0;) text.append(buffer, read);
        std::fclose(file);
        std::fwrite(text.data(), 1, text.size(), stderr);
        return text;
    }

private:
    std::FILE* file = nullptr;
    int saved = -1;
};

void Registers(std::vector<std::uint32_t>& words, std::uint32_t first, std::span<const std::uint32_t> values) {
    words.push_back(0xc0007600u | (static_cast<std::uint32_t>(values.size()) << 16u));
    words.push_back(first);
    words.insert(words.end(), values.begin(), values.end());
}

std::vector<std::uint32_t> Prologue(const std::uint32_t* program, std::uint32_t eight) {
    std::vector<std::uint32_t> words;
    const auto address = reinterpret_cast<std::uintptr_t>(program);
    const std::array<std::uint32_t, 2> location{static_cast<std::uint32_t>(address >> 8u), static_cast<std::uint32_t>(address >> 40u)};
    Registers(words, 0x20c, location);
    const std::array<std::uint32_t, 3> shape{Lanes, 1u, 1u};
    Registers(words, 0x207, shape);
    const std::array<std::uint32_t, 1> resources{10u << 1u};
    Registers(words, 0x213, resources);
    const auto output = BufferDescriptor(Output.data(), sizeof(Output));
    const std::array<std::uint32_t, 9> user{Low(Table.data()), High(Table.data()), 0u, 0u, output[0], output[1], output[2], output[3], eight};
    Registers(words, 0x240, user);
    const std::array<std::uint32_t, 1> nine{SetValue};
    Registers(words, 0x249, nine);
    return words;
}

void Dispatch(std::vector<std::uint32_t>& words) {
    words.insert(words.end(), {0xc0031500u, 1u, 1u, 1u, 0x8041u});
}

std::size_t LoadRegisters(std::vector<std::uint32_t>& words, const void* source, std::uint32_t first, std::uint32_t count) {
    const auto cursor = words.size();
    words.insert(words.end(), {0xc0036300u, Low(source), High(source), first, count});
    return cursor;
}

void CheckOutput(std::uint32_t expected, const std::string& what) {
    AgcDriver::GuestMemory::FlushGpuWrites(reinterpret_cast<std::uintptr_t>(Output.data()), sizeof(Output));
    for (std::uint32_t lane = 0; lane < Lanes; ++lane) Require(Output[lane] == expected, what + ": lane " + std::to_string(lane) + " stored " + Word(Output[lane]) + ", expected " + Word(expected));
}

std::string Submit(std::vector<std::uint32_t>& words, const std::function<void()>& afterSubmit = {}) {
    Output.fill(Untouched);
    Packet packet{words.data(), static_cast<std::uint32_t>(words.size()), 0, {}};
    StderrCapture log;
    std::string failure;
    try {
        AgcDriver::Submit(&packet, 0);
        if (afterSubmit) afterSubmit();
        AgcDriverWaitIdle_nid_postfix();
    } catch (const std::exception& error) {
        failure = error.what();
    }
    auto text = log.Finish();
    Require(failure.empty(), "the submission failed: " + failure);
    return text;
}

std::string LineOf(const std::string& log, const std::string& kind, const std::string& program) {
    const auto prefix = "[dispatch-data] " + kind + " ";
    for (std::size_t begin = 0; begin < log.size();) {
        auto end = log.find('\n', begin);
        if (end == std::string::npos) end = log.size();
        const auto line = log.substr(begin, end - begin);
        if (line.rfind(prefix, 0) == 0 && line.find("program=" + program + " ") != std::string::npos) return line;
        begin = end + 1;
    }
    throw std::runtime_error("dispatch data trace: no '" + kind + "' line for program " + program + " in:\n" + log);
}

std::string Field(const std::string& line, const std::string& key) {
    const auto start = line.find(" " + key + "=");
    Require(start != std::string::npos, "no " + key + " in: " + line);
    const auto begin = start + key.size() + 2;
    const auto end = line.find(' ', begin);
    return line.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
}

struct Scenario {
    std::string pairLog;
    std::string rangeLog;
    std::string unlistedLog;
    std::string segmentLog;
    std::size_t pairCursor = 0;
    std::size_t rangeCursor = 0;
    std::size_t segmentNine = 0;
    std::vector<std::uint32_t> segment;
};

Scenario Run() {
    Scenario run;
    Table = {};
    for (std::uint32_t i = 0; i < Table.size(); ++i) Table[i] = 0x7a000000u | i;

    auto pair = Prologue(StoreNine.data(), 0u);
    pair.insert(pair.end(), {0xc0053c00u, 0x13u, Low(&Gate), High(&Gate), 1u, 0xffffffffu, 0x19u});
    Pairs = {0x249u, PairValue};
    run.pairCursor = LoadRegisters(pair, Pairs.data(), 0x80000000u, 1u);
    Dispatch(pair);
    std::atomic_ref<std::uint32_t>(Gate).store(0);
    run.pairLog = Submit(pair, [] {
        Pairs[1] = ChangedPairValue;
        std::atomic_ref<std::uint32_t>(Gate).store(1);
    });
    CheckOutput(PairValue, "a LOAD_SH_REG_INDEX pair list read at submission");

    auto range = Prologue(StoreNine.data(), 0u);
    Range = {RangeEight, RangeValue};
    run.rangeCursor = LoadRegisters(range, Range.data(), 0x248u, 2u);
    Dispatch(range);
    run.rangeLog = Submit(range);
    CheckOutput(RangeValue, "a LOAD_SH_REG_INDEX register range");

    auto unlisted = Prologue(StoreEight.data(), UnlistedEight);
    Dispatch(unlisted);
    run.unlistedLog = Submit(unlisted);
    CheckOutput(UnlistedEight, "a program that is not listed");

    run.segment = Prologue(StoreNine.data(), 0u);
    run.segmentNine = run.segment.size() - 1;
    run.segment[run.segmentNine] = SegmentValue;
    Dispatch(run.segment);
    std::vector<std::uint32_t> call{0xc0023f00u, Low(run.segment.data()), High(run.segment.data()), static_cast<std::uint32_t>(run.segment.size())};
    run.segmentLog = Submit(call);
    CheckOutput(SegmentValue, "a SET_SH_REG in an indirect buffer");
    return run;
}

void CheckPlain(const Scenario& run) {
    for (const auto* log : {&run.pairLog, &run.rangeLog, &run.unlistedLog, &run.segmentLog}) Require(log->find("[dispatch-data]") == std::string::npos, "the trace printed with APS5_TRACE_DISPATCH_DATA unset:\n" + *log);
}

void CheckTraced(const Scenario& run) {
    const auto program = HexAddress(StoreNine.data());
    const auto pairParsed = LineOf(run.pairLog, "parsed", program);
    Require(Field(pairParsed, "s9") == Word(PairValue) && Field(pairParsed, "user") == "10" && Field(pairParsed, "groups") == "1x1x1", "the parsed line does not hold the loaded s9: " + pairParsed);
    const auto pairProvenance = LineOf(run.pairLog, "provenance", program);
    const auto pairNine = Field(pairProvenance, "s9");
    const auto pairExpected = ":" + std::to_string(run.pairCursor) + ",src=" + HexAddress(&Pairs[1]) + ",used=" + Word(PairValue) + ",now=" + Word(ChangedPairValue) + ",list=submission";
    Require(pairNine.rfind("63@", 0) == 0 && pairNine.size() > pairExpected.size() && pairNine.compare(pairNine.size() - pairExpected.size(), pairExpected.size(), pairExpected) == 0, "the pair list writer of s9 is not reported as 0x63 from its array: " + pairProvenance);
    Require(Field(pairProvenance, "s8").rfind("76@", 0) == 0 && Field(pairProvenance, "s8").find("src=") == std::string::npos, "the SET_SH_REG writer of s8 outside an indirect buffer is not reported without an address: " + pairProvenance);
    Require(pairProvenance.find(" s10=") == std::string::npos, "a word past the program's user count is reported: " + pairProvenance);
    const auto table = LineOf(run.pairLog, "table", program);
    Require(Field(table, "P") == HexAddress(Table.data()) && table.find("+40: " + Word(Table[16]) + " " + Word(Table[17])) != std::string::npos && table.find("+e0: " + Word(Table[56])) != std::string::npos, "the table line does not hold the words at s1:s0: " + table);
    const auto pairResult = LineOf(run.pairLog, "result", program);
    Require(Field(pairResult, "path") == "capture", "the first dispatch's result is not from a capture: " + pairResult);
    Require(pairResult.find(Word(PairValue)) != std::string::npos, "the result words do not hold the loaded s9: " + pairResult);
    const auto pairRecorded = LineOf(run.pairLog, "recorded", program);
    Require(Field(pairRecorded, "path") == "fresh" && Field(pairRecorded, "groups") == "1x1x1", "the first dispatch is not recorded as a fresh build: " + pairRecorded);
    Require(pairRecorded.find(Word(PairValue)) != std::string::npos, "the recorded words do not hold the loaded s9: " + pairRecorded);

    const auto rangeProvenance = LineOf(run.rangeLog, "provenance", program);
    const auto rangeNine = Field(rangeProvenance, "s9");
    const auto rangeExpected = ":" + std::to_string(run.rangeCursor) + ",src=" + HexAddress(&Range[1]) + ",used=" + Word(RangeValue) + ",now=" + Word(RangeValue) + ",list=submission";
    Require(rangeNine.rfind("63@", 0) == 0 && rangeNine.size() > rangeExpected.size() && rangeNine.compare(rangeNine.size() - rangeExpected.size(), rangeExpected.size(), rangeExpected) == 0, "the range writer of s9 is not reported from its array element: " + rangeProvenance);
    const auto rangeEight = Field(rangeProvenance, "s8");
    Require(rangeEight.find(",src=" + HexAddress(&Range[0]) + ",used=" + Word(RangeEight)) != std::string::npos, "the range writer of s8 is not reported from the first array element: " + rangeProvenance);
    const auto reread = LineOf(run.rangeLog, "reread", program);
    Require(reread.find(" s9=" + HexAddress(&Pairs[1]) + ":" + Word(PairValue) + "->" + Word(ChangedPairValue)) != std::string::npos && Field(reread, "of") == Field(pairParsed, "seq"), "the next listed dispatch did not read the earlier dispatch's source again: " + reread);
    const auto rangeResult = LineOf(run.rangeLog, "result", program);
    Require(rangeResult.find(Word(RangeValue)) != std::string::npos, "the second dispatch's result words do not hold its s9: " + rangeResult);
    const auto rangeRecorded = LineOf(run.rangeLog, "recorded", program);
    Require(rangeRecorded.find(Word(RangeValue)) != std::string::npos, "the second dispatch's recorded words do not hold its s9: " + rangeRecorded);

    Require(run.unlistedLog.find("[dispatch-data]") == std::string::npos, "a program that is not listed was traced:\n" + run.unlistedLog);

    const auto segmentProvenance = LineOf(run.segmentLog, "provenance", program);
    const auto segmentNine = Field(segmentProvenance, "s9");
    const auto segmentExpected = ":" + std::to_string(run.segmentNine - 2) + ",src=" + HexAddress(&run.segment[run.segmentNine]) + ",used=" + Word(SegmentValue) + ",now=" + Word(SegmentValue);
    Require(segmentNine.rfind("76@", 0) == 0 && segmentNine.size() >= segmentExpected.size() && segmentNine.compare(segmentNine.size() - segmentExpected.size(), segmentExpected.size(), segmentExpected) == 0, "the SET_SH_REG writer of s9 in an indirect buffer is not reported with its payload address: " + segmentProvenance);
}

}

int main(int argc, char** argv) {
    try {
        const bool traced = argc == 2 && std::string_view(argv[1]) == "traced";
        Require(argc == 1 || traced, "usage: [traced]");
        if (traced) {
            Require(setenv("APS5_TRACE_DISPATCH_DATA", HexAddress(StoreNine.data()).c_str(), 1) == 0, "cannot set APS5_TRACE_DISPATCH_DATA");
        } else {
            Require(unsetenv("APS5_TRACE_DISPATCH_DATA") == 0, "cannot unset APS5_TRACE_DISPATCH_DATA");
        }
        {
            const auto device = OpenVulkanTestDevice();
            if (!device) return VulkanTestSkipped;
        }
        const auto run = Run();
        if (traced) CheckTraced(run);
        else CheckPlain(run);
        AgcDriverShutdown_nid_postfix();
        std::printf("dispatch data trace tests passed (%s)\n", traced ? "traced" : "switch unset");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        try {
            AgcDriverShutdown_nid_postfix();
        } catch (const std::exception&) {
        }
        return 1;
    }
}
