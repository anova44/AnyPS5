#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "prx/libc/include/GuestArena.hpp"
#include "prx/libc/include/GuestWriteWatch.hpp"
#include "Recompiler.hpp"
#include "VulkanTestDevice.hpp"
#include "ExecutionHelpers.hpp"
#include "tests/TemporaryFile.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <span>
#include <string>
#include <vector>

namespace {

using AgcDriver::Graphics::Require;
using ShaderRecompiler::ShaderStage;

constexpr std::uint32_t Threads = 32;
constexpr std::uint32_t Bytes = Threads * 4u;
constexpr std::uint32_t Sentinel = 0xdeadbeefu;
constexpr std::size_t Piece = 65536;
constexpr std::size_t BlockBytes = 6 * Piece;
constexpr std::array<std::uint32_t, 3> Group{Threads, 1u, 1u};
constexpr std::array<std::uint32_t, 3> IndirectThreads{~0u, ~0u, ~0u};

constexpr std::uint32_t Vop2(std::uint32_t opcode, std::uint32_t destination, std::uint32_t source0, std::uint32_t source1) {
    return (opcode << 25u) | (destination << 17u) | (source1 << 9u) | source0;
}

constexpr std::uint32_t BufferOperands(std::uint32_t data, std::uint32_t address, std::uint32_t resource) {
    return (0x80u << 24u) | (resource << 16u) | (data << 8u) | address;
}

constexpr std::array<std::uint32_t, 21> Program(std::uint32_t added) {
    return {
        Vop2(0x1au, 1u, 0x82u, 0u),
        0xf4080100u, 0xfa000000u,
        0xf4080200u, 0xfa000010u,
        0xbf8cc07fu,
        0xe0301000u, BufferOperands(2u, 1u, 1u),
        0xe0301000u, BufferOperands(3u, 1u, 2u),
        0xbf8c3f70u,
        0xf4080100u, 0xfa000020u,
        0xbf8cc07fu,
        Vop2(0x25u, 2u, 0x102u, 3u),
        Vop2(0x25u, 2u, 2u, 2u),
        Vop2(0x25u, 2u, 0xffu, 2u), added,
        0xe0701000u, BufferOperands(2u, 1u, 1u),
        0xbf810000u,
    };
}

constexpr std::uint32_t DirectAdded = 0x00010000u;
constexpr std::uint32_t GpuLimitAdded = 0x00020000u;
constexpr std::uint32_t CpuLimitAdded = 0x00030000u;
alignas(256) constexpr std::array<std::uint32_t, 21> DirectCode = Program(DirectAdded);
alignas(256) constexpr std::array<std::uint32_t, 21> GpuLimitCode = Program(GpuLimitAdded);
alignas(256) constexpr std::array<std::uint32_t, 21> CpuLimitCode = Program(CpuLimitAdded);
alignas(256) std::array<std::uint32_t, 12> Table{};
alignas(256) std::array<std::uint32_t, 4> HostArguments{};

class GuestBlock {
public:
    GuestBlock() {
#ifdef _WIN32
        block = static_cast<std::uint8_t*>(GuestArena::GuestArenaAllocate_nid_postfix(BlockBytes, Piece));
        if (block != nullptr) GuestArena::GuestArenaCommit_nid_postfix(block, BlockBytes, PAGE_READWRITE, BlockBytes);
#else
        constexpr std::uintptr_t alignment = Piece;
        void* mapped = mmap(nullptr, BlockBytes + alignment, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mapped != MAP_FAILED) {
            const auto begin = reinterpret_cast<std::uintptr_t>(mapped);
            const auto aligned = (begin + alignment - 1) & ~(alignment - 1);
            if (aligned != begin) munmap(mapped, aligned - begin);
            if (aligned + BlockBytes != begin + BlockBytes + alignment) munmap(reinterpret_cast<void*>(aligned + BlockBytes), begin + alignment - aligned);
            block = reinterpret_cast<std::uint8_t*>(aligned);
            GuestWriteWatch::GuestWriteWatchRegister_nid_postfix(block, BlockBytes);
        }
#endif
        Require(block != nullptr, "dispatch move data: cannot allocate the guest block");
        GuestAllocations::Mutation().Add(block, BlockBytes, true, true, true);
    }

    ~GuestBlock() {
        GuestAllocations::Mutation().Remove(block);
#ifdef _WIN32
        GuestArena::GuestArenaReset_nid_postfix(block, BlockBytes);
        GuestArena::GuestArenaRelease_nid_postfix(block, BlockBytes);
#else
        munmap(block, BlockBytes);
        GuestWriteWatch::GuestWriteWatchUnregister_nid_postfix(block, BlockBytes);
#endif
    }

    GuestBlock(const GuestBlock&) = delete;
    GuestBlock& operator=(const GuestBlock&) = delete;

    std::uint32_t* Input(std::size_t index) const { return reinterpret_cast<std::uint32_t*>(block + index * Piece); }
    std::uint32_t* Shared() const { return reinterpret_cast<std::uint32_t*>(block + 3 * Piece); }
    std::uint32_t* Output() const { return reinterpret_cast<std::uint32_t*>(block + 4 * Piece); }
    std::uint32_t* Arguments() const { return reinterpret_cast<std::uint32_t*>(block + 5 * Piece); }

private:
    std::uint8_t* block = nullptr;
};

class StderrCapture {
public:
    StderrCapture() {
        std::fflush(stderr);
        file = TemporaryFile::Open();
        Require(file != nullptr, "dispatch move data: cannot open a temporary file for stderr");
#ifdef _WIN32
        saved = _dup(_fileno(stderr));
        _dup2(_fileno(file), _fileno(stderr));
#else
        saved = dup(fileno(stderr));
        dup2(fileno(file), fileno(stderr));
#endif
    }

    ~StderrCapture() {
        if (saved >= 0) static_cast<void>(Finish());
    }

    StderrCapture(const StderrCapture&) = delete;
    StderrCapture& operator=(const StderrCapture&) = delete;

    std::string Finish() {
        std::fflush(stderr);
#ifdef _WIN32
        _dup2(saved, _fileno(stderr));
        _close(saved);
#else
        dup2(saved, fileno(stderr));
        close(saved);
#endif
        saved = -1;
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

enum class Limit { None, Gpu, Cpu };

struct Round {
    std::size_t input;
    std::uint32_t word;
    std::uint32_t threads;
};

std::string Word(std::uint32_t value) {
    char text[16];
    std::snprintf(text, sizeof(text), "%08x", value);
    return text;
}

std::string ProgramText(std::span<const std::uint32_t> code) {
    char text[32];
    std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(code.data())));
    return text;
}

ShaderRecompiler::RecompileResult Compile(AgcDriver::VulkanDevice& device, std::span<const std::uint32_t> code, const GuestBlock& guest, const std::uint32_t* input, std::uint32_t word, Limit limit) {
    const auto in = BufferDescriptor(input, Bytes);
    const auto shared = BufferDescriptor(guest.Shared(), Bytes);
    const auto out = BufferDescriptor(guest.Output(), Bytes);
    std::copy(in.begin(), in.end(), Table.begin());
    std::copy(shared.begin(), shared.end(), Table.begin() + 4);
    std::copy(out.begin(), out.end(), Table.begin() + 8);
    const auto table = reinterpret_cast<std::uintptr_t>(Table.data());
    const std::vector<std::uint32_t> userData{static_cast<std::uint32_t>(table), static_cast<std::uint32_t>(table >> 32u), word};
    const std::span<const std::uint32_t> tableWords(Table);
    const std::array<ShaderRecompiler::MemoryRegion, 2> memory{{{reinterpret_cast<std::uintptr_t>(code.data()), std::as_bytes(code)}, {table, std::as_bytes(tableWords)}}};
    const ShaderRecompiler::ShaderComputeStageInfo compute{Group, 0u, {false, false, false}, false, 1, limit == Limit::None ? std::array<std::uint32_t, 3>{} : IndirectThreads};
    ShaderRecompiler::RecompileRequest request{
        {ShaderStage::Compute, reinterpret_cast<std::uintptr_t>(code.data()), code, 0, {}},
        {32, 0, userData, compute, std::nullopt, std::nullopt, memory},
        device.Target(),
        {0, 0, 0, 0}
    };
    request.useCache = true;
    return ShaderRecompiler::Recompile(request);
}

std::vector<std::uint32_t> ShaderDataWords(const ShaderRecompiler::RecompileResult& compiled) {
    for (const auto& binding : compiled.bindings) {
        if (binding.role == ShaderRecompiler::DescriptorRole::ShaderData) return binding.guestDescriptor;
    }
    return {};
}

void Fill(std::uint32_t* where, std::uint32_t first) {
    for (std::uint32_t index = 0; index < Threads; ++index) where[index] = first + index * 7u;
}

void Expect(const GuestBlock& guest, const Round& round, std::uint32_t added, const std::string& what) {
    const auto* input = guest.Input(round.input);
    const auto* output = guest.Output();
    for (std::uint32_t lane = 0; lane < Threads; ++lane) {
        const auto expected = lane < round.threads ? input[lane] + guest.Shared()[lane] + round.word + added : Sentinel;
        Require(output[lane] == expected, "dispatch move data: " + what + ": lane " + std::to_string(lane) + " is " + Hex(output[lane]) + ", expected " + Hex(expected) + (lane < round.threads ? " (its own input, the shared input, its own user word)" : " (past its thread limit, so unwritten)"));
    }
}

struct Movement {
    std::uint64_t checked, moved, refused, inPlace;
};

Movement Since(const AgcDriver::VulkanDevice::DispatchMoveCount& before) {
    const auto now = AgcDriver::VulkanDevice::DispatchMoveCounts();
    return {now.checked - before.checked, now.moved - before.moved, now.refused - before.refused, now.inPlace - before.inPlace};
}

std::vector<std::string> RecordedLines(const std::string& log, std::span<const std::uint32_t> code) {
    const auto head = "[dispatch-data] recorded program=" + ProgramText(code) + " ";
    std::vector<std::string> lines;
    for (std::size_t start = log.find(head); start != std::string::npos; start = log.find(head, start + 1)) {
        const auto end = log.find_first_of("\r\n", start);
        lines.push_back(log.substr(start, end == std::string::npos ? std::string::npos : end - start));
    }
    return lines;
}

std::string Field(const std::string& line, const std::string& key) {
    const auto start = line.find(" " + key + "=");
    Require(start != std::string::npos, "dispatch move data: no " + key + " in: " + line);
    const auto begin = start + key.size() + 2;
    const auto end = line.find(line[begin] == '[' ? ']' : ' ', begin);
    return line.substr(begin, end == std::string::npos ? std::string::npos : end - begin + (line[begin] == '[' ? 1 : 0));
}

bool RunCase(AgcDriver::VulkanDevice& device, const GuestBlock& guest, std::span<const std::uint32_t> code, std::uint32_t added, Limit limit, const char* name) {
    const std::array<Round, 3> rounds{{{0, 0x11110000u, limit == Limit::None ? Threads : 20u}, {1, 0x22220000u, limit == Limit::None ? Threads : 27u}, {2, 0x33330000u, limit == Limit::None ? Threads : 9u}}};
    std::vector<ShaderRecompiler::RecompileResult> compiled;
    for (const auto& round : rounds) compiled.push_back(Compile(device, code, guest, guest.Input(round.input), round.word, limit));
    for (std::size_t index = 1; index < compiled.size(); ++index) {
        Require(compiled[index].PipelineVariantId() == compiled[0].PipelineVariantId(), std::string("dispatch move data: ") + name + ": the dispatches do not share one module, so they cannot share a template");
        Require(ShaderDataWords(compiled[index]) != ShaderDataWords(compiled[index - 1]), std::string("dispatch move data: ") + name + ": consecutive dispatches have the same ShaderData words");
    }
    Require(compiled[0].dispatchThreadLimit == (limit != Limit::None), std::string("dispatch move data: ") + name + ": the program does not read the dispatch thread limit as expected");
    std::uint32_t* arguments = limit == Limit::Gpu ? guest.Arguments() : HostArguments.data();
    AgcDriver::VulkanDevice::DispatchMoveCount before{};
    bool countsOnCpu = false;
    StderrCapture capture;
    for (std::size_t index = 0; index < rounds.size(); ++index) {
        const auto& round = rounds[index];
        std::fill(guest.Output(), guest.Output() + Threads, Sentinel);
        if (index == 1) before = AgcDriver::VulkanDevice::DispatchMoveCounts();
        const auto program = reinterpret_cast<std::uintptr_t>(code.data());
        if (limit == Limit::None) {
            device.Dispatch(compiled[index], 1, 1, 1, {}, program);
        } else {
            arguments[0] = round.threads;
            arguments[1] = 1;
            arguments[2] = 1;
            const auto outcome = device.DispatchIndirect(compiled[index], reinterpret_cast<std::uintptr_t>(arguments), {}, program, nullptr, nullptr, Group);
            if (limit == Limit::Cpu) Require(outcome.cpuReason != 0, std::string("dispatch move data: ") + name + ": the thread counts outside guest memory were not read on the CPU");
            countsOnCpu = countsOnCpu || outcome.cpuReason != 0;
        }
        device.WaitIdle();
        Expect(guest, round, added, std::string(name) + ", dispatch " + std::to_string(index + 1));
    }
    const auto log = capture.Finish();
    const auto step = Since(before);
    std::printf("dispatch move data: %s: checked %llu, moved %llu, refused %llu, read in place %llu\n", name, static_cast<unsigned long long>(step.checked), static_cast<unsigned long long>(step.moved), static_cast<unsigned long long>(step.refused), static_cast<unsigned long long>(step.inPlace));
    if (step.checked == 0) return false;
    if (limit == Limit::Gpu) Require(!countsOnCpu, std::string("dispatch move data: ") + name + ": thread counts in guest memory were read on the CPU");
    Require(step.moved == 2 && step.refused == 0 && step.inPlace == 2, std::string("dispatch move data: ") + name + ": dispatches 2 and 3 were not served by the template with their input read in place");
    const auto lines = RecordedLines(log, code);
    Require(lines.size() == rounds.size(), std::string("dispatch move data: ") + name + ": " + std::to_string(lines.size()) + " recorded trace lines, expected " + std::to_string(rounds.size()));
    for (std::size_t index = 1; index < rounds.size(); ++index) {
        const auto& line = lines[index];
        Require(Field(line, "path") == "moved" && Field(line, "boundCopy") == "overlay", std::string("dispatch move data: ") + name + ": dispatch " + std::to_string(index + 1) + " was not recorded with its own data copy: " + line);
        const auto bound = Field(line, "bound");
        Require(bound.find(Word(rounds[index].word)) != std::string::npos && bound.find(Word(rounds[index - 1].word)) == std::string::npos && bound.find(Word(rounds[0].word)) == std::string::npos, std::string("dispatch move data: ") + name + ": the bound data copy of dispatch " + std::to_string(index + 1) + " does not hold its own user word: " + line);
    }
    return true;
}

}

int main() {
    try {
        const std::string traced = ProgramText(DirectCode) + "," + ProgramText(GpuLimitCode) + "," + ProgramText(CpuLimitCode);
        Require(setenv("APS5_TRACE_DISPATCH_DATA", traced.c_str(), 1) == 0, "dispatch move data: cannot set APS5_TRACE_DISPATCH_DATA");
        GuestBlock guest;
        const auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        for (std::size_t index = 0; index < 3; ++index) Fill(guest.Input(index), 0x1000u * static_cast<std::uint32_t>(index + 1));
        Fill(guest.Shared(), 0x40u);
        struct Case {
            std::span<const std::uint32_t> code;
            std::uint32_t added;
            Limit limit;
            const char* name;
        };
        const std::array<Case, 3> cases{{
            {DirectCode, DirectAdded, Limit::None, "moved dispatches without thread dimensions"},
            {GpuLimitCode, GpuLimitAdded, Limit::Gpu, "moved indirect thread-dimension dispatches, counts read on the GPU"},
            {CpuLimitCode, CpuLimitAdded, Limit::Cpu, "moved indirect thread-dimension dispatches, counts read on the CPU"},
        }};
        std::vector<std::string> failures;
        bool exercised = true;
        for (const auto& entry : cases) {
            try {
                exercised = RunCase(*device, guest, entry.code, entry.added, entry.limit, entry.name) && exercised;
            } catch (const std::exception& error) {
                failures.push_back(error.what());
            }
        }
        for (const auto& failure : failures) std::cerr << failure << '\n';
        if (!failures.empty()) return 1;
        if (!exercised) {
            std::puts("dispatch move data: the device kept no template (no host imports); the moved-buffer path is not exercised");
            return VulkanTestSkipped;
        }
        std::puts("dispatch move data tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
