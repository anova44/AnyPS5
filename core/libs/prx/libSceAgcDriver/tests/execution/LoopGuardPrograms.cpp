#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/BdaResources.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Draw.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "Recompiler.hpp"
#include "ShaderDiskCache.hpp"
#include "VulkanTestDevice.hpp"
#include "ExecutionHelpers.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <vector>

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

Program Compile(const AgcDriver::VulkanDevice& device, std::uint64_t address, std::span<const std::uint32_t> code = MarkerLoopCode) {
    const std::array<ShaderRecompiler::MemoryRegion, 1> memory{{{address, std::as_bytes(code)}}};
    const auto descriptor = BufferDescriptor(Words.data(), static_cast<std::uint32_t>(Words.size() * sizeof(Words[0])));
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
        std::puts("loop guard programs tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
