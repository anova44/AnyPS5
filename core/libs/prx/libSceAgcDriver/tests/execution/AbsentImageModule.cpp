#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Draw.hpp"
#include "prx/libSceAgcDriver/Graphics/include/TextureTiling.hpp"
#include "Recompiler.hpp"
#include "VulkanTestDevice.hpp"
#include "ExecutionHelpers.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <span>
#include <string>
#include <vector>

namespace {

using AgcDriver::Graphics::Require;
using ShaderRecompiler::ShaderStage;

constexpr std::uint32_t Threads = 32;
constexpr std::uint32_t Size = 8;
constexpr std::uint32_t LaneDwords = 16;
constexpr std::uint32_t Format32SInt = 21;
constexpr std::uint32_t Format2101010UInt = 48;
constexpr std::uint32_t Type2D = 9;
constexpr std::uint32_t SwizzleX111 = 0x24cu;
constexpr std::uint32_t IdentitySwizzle = 0xfacu;
constexpr std::uint32_t SwizzleOnes = 0x249u;
constexpr std::uint32_t SampleX = 3;
constexpr std::uint32_t SampleY = 5;
constexpr std::uint32_t OneX = 0x31014fa9u;
constexpr std::array<std::uint32_t, 4> LinearSampler{0x00000092u, 0x00fff000u, 0x00500000u, 0u};

using LaneWords = std::array<std::uint32_t, Threads * LaneDwords>;

alignas(256) LaneWords Output{};
alignas(256) std::array<std::uint8_t, 4096> Integers{};
alignas(256) std::array<std::uint8_t, 4096> Packed{};
alignas(256) std::array<std::uint8_t, 256> Input{};

constexpr std::array<std::uint32_t, 22> Program(std::uint32_t loaded, std::uint32_t formatted) {
    return {
        0x34060086u, 0x7e2802ffu, 0x3ef00000u, 0x7e2a02ffu, 0x3f300000u, 0xf09c0f08u, 0x00610a14u, 0x362c0087u,
        0x7e2e0280u, 0xf0000f08u, 0x00040016u | (loaded << 8u), 0xe0002000u, 0x80060000u | (formatted << 8u), 0xbf8c3f70u,
        0xe0781000u, 0x80000a03u, 0xe0781010u, 0x80000003u | (loaded << 8u), 0xe0701020u, 0x80000003u | (formatted << 8u), 0xbf810000u, 0xbf810000u,
    };
}

alignas(256) constexpr auto BufferFirst = Program(14u, 18u);
alignas(256) constexpr auto PresentFirst = Program(24u, 28u);
alignas(256) constexpr auto ImageFirst = Program(30u, 34u);

enum class Use : std::uint32_t { AbsentBuffer, AbsentImage, Present };

const char* UseName(Use use) {
    switch (use) {
        case Use::AbsentBuffer: return "absent buffer";
        case Use::AbsentImage: return "absent image";
        case Use::Present: return "both present";
    }
    return "unknown";
}

struct Order {
    const char* name;
    std::span<const std::uint32_t> code;
    std::array<Use, 3> uses;
    std::size_t covered;
    std::size_t covering;
};

struct Outcome {
    ShaderRecompiler::RecompileResult result;
    LaneWords output;
    std::uint64_t created;
};

std::uint32_t PitchBytes(std::uint32_t format, std::size_t storage) {
    const auto mips = AgcDriver::Graphics::ComputeMipLayout(AgcDriver::Graphics::TextureTileMode::kLinear, format, Size, Size, 1u);
    Require(AgcDriver::Graphics::ComputeSurfaceSize(mips, 1) <= storage, "absent image module: a texture does not fit its storage");
    return mips[0].pitchBytes;
}

std::int32_t Integer(std::uint32_t x, std::uint32_t y) {
    return -static_cast<std::int32_t>(100u * x + 7u * y + 1u);
}

std::uint32_t PackedTexel(std::uint32_t x) {
    return (x & 3u) | ((x + 1u) << 2u) | ((2u * x + 3u) << 12u) | ((3u * x + 5u) << 22u);
}

void Fill() {
    const auto integerPitch = PitchBytes(Format32SInt, Integers.size());
    const auto packedPitch = PitchBytes(Format2101010UInt, Packed.size());
    Integers.fill(0x5au);
    Packed.fill(0x5au);
    for (std::uint32_t y = 0; y < Size; ++y) {
        for (std::uint32_t x = 0; x < Size; ++x) {
            const auto integer = static_cast<std::uint32_t>(Integer(x, y));
            const auto packed = PackedTexel(x);
            std::memcpy(Integers.data() + static_cast<std::size_t>(y) * integerPitch + x * 4u, &integer, sizeof(integer));
            std::memcpy(Packed.data() + static_cast<std::size_t>(y) * packedPitch + x * 4u, &packed, sizeof(packed));
        }
    }
    for (std::uint32_t index = 0; index < Input.size(); ++index) Input[index] = static_cast<std::uint8_t>(index * 41u + 3u);
}

std::array<std::uint32_t, 8> TextureDescriptor(const void* texels, std::uint32_t format, std::uint32_t swizzle) {
    const auto address = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(texels));
    return {
        static_cast<std::uint32_t>(address >> 8u),
        static_cast<std::uint32_t>((address >> 40u) & 0xffu) | (format << 20u) | (((Size - 1u) & 3u) << 30u),
        ((Size - 1u) >> 2u) | ((Size - 1u) << 14u),
        swizzle | (Type2D << 28u),
        0u,
        0u,
        0u,
        0u,
    };
}

Outcome Run(AgcDriver::VulkanDevice& device, std::span<const std::uint32_t> code, Use use) {
    Output.fill(0xdeadbeefu);
    std::vector<std::uint32_t> userData(28, 0u);
    const auto output = BufferDescriptor(Output.data(), static_cast<std::uint32_t>(Output.size() * 4u));
    const auto integers = TextureDescriptor(Integers.data(), Format32SInt, SwizzleX111);
    auto packed = TextureDescriptor(Packed.data(), Format2101010UInt, IdentitySwizzle);
    if (use == Use::AbsentImage) packed = {0u, 0u, 0u, SwizzleOnes, 0u, 0u, 0u, 0u};
    auto buffer = BufferDescriptor(Input.data(), Threads);
    buffer[1] |= 4u << 16u;
    buffer[3] = OneX;
    if (use == Use::AbsentBuffer) buffer = {0u, 4u << 16u, 0u, OneX};
    std::copy(output.begin(), output.end(), userData.begin());
    std::copy(integers.begin(), integers.end(), userData.begin() + 4);
    std::copy(LinearSampler.begin(), LinearSampler.end(), userData.begin() + 12);
    std::copy(packed.begin(), packed.end(), userData.begin() + 16);
    std::copy(buffer.begin(), buffer.end(), userData.begin() + 24);
    const std::array<ShaderRecompiler::MemoryRegion, 1> memory{{{reinterpret_cast<std::uintptr_t>(code.data()), std::as_bytes(code)}}};
    const ShaderRecompiler::ShaderComputeStageInfo compute{{Threads, 1, 1}, 0u, {true, false, false}, false, 1};
    ShaderRecompiler::RecompileRequest request{
        {ShaderStage::Compute, reinterpret_cast<std::uintptr_t>(code.data()), code, 0, {}},
        {32, 0, userData, compute, std::nullopt, std::nullopt, memory},
        device.Target(),
        {0, 0, 0, 128}
    };
    request.useCache = true;
    const auto before = AgcDriver::VulkanDevice::ComputePipelineCounts().created;
    auto result = ShaderRecompiler::Recompile(request);
    device.Dispatch(result, 1, 1, 1, {}, reinterpret_cast<std::uintptr_t>(code.data()));
    device.WaitIdle();
    return {std::move(result), Output, AgcDriver::VulkanDevice::ComputePipelineCounts().created - before};
}

void Check(const Order& order, Use use, const LaneWords& output) {
    const auto prefix = std::string(order.name) + ", " + UseName(use) + ": lane ";
    const std::array<std::uint32_t, 4> sample{static_cast<std::uint32_t>(Integer(SampleX, SampleY)), 1u, 1u, 1u};
    for (std::uint32_t lane = 0; lane < Threads; ++lane) {
        const auto* words = output.data() + lane * LaneDwords;
        for (std::uint32_t component = 0; component < 4u; ++component) {
            Require(words[component] == sample[component], prefix + std::to_string(lane) + " sampled component " + std::to_string(component) + " as " + Hex(words[component]) + ", expected " + Hex(sample[component]));
        }
        if (use == Use::AbsentImage) {
            Require(words[4] == 0u, prefix + std::to_string(lane) + " loaded " + Hex(words[4]) + " from the absent image, expected 0");
        } else {
            const auto texel = PackedTexel(lane & 7u);
            const std::array<std::uint32_t, 4> loaded{texel & 3u, (texel >> 2u) & 0x3ffu, (texel >> 12u) & 0x3ffu, (texel >> 22u) & 0x3ffu};
            for (std::uint32_t component = 0; component < 4u; ++component) {
                Require(words[4u + component] == loaded[component], prefix + std::to_string(lane) + " loaded component " + std::to_string(component) + " as " + Hex(words[4u + component]) + ", expected " + Hex(loaded[component]));
            }
        }
        const auto formatted = use == Use::AbsentBuffer ? 0u : 1u;
        Require(words[8] == formatted, prefix + std::to_string(lane) + " loaded " + Hex(words[8]) + " through the formatted buffer, expected " + Hex(formatted));
    }
}

void CheckOrders(AgcDriver::VulkanDevice& device) {
    const bool shared = std::getenv("APS5_SHARED_NULL_SLOTS") != nullptr;
    Fill();
    const std::array<Order, 3> orders{{
        {"absent buffer first", BufferFirst, {Use::AbsentBuffer, Use::AbsentImage, Use::Present}, 2u, 1u},
        {"both present first", PresentFirst, {Use::Present, Use::AbsentBuffer, Use::AbsentImage}, 1u, 0u},
        {"absent image first", ImageFirst, {Use::AbsentImage, Use::AbsentBuffer, Use::Present}, 2u, 1u},
    }};
    std::array<std::vector<LaneWords>, 3> outputs;
    for (const auto& order : orders) {
        std::array<Outcome, 3> outcomes;
        for (std::size_t index = 0; index < order.uses.size(); ++index) {
            outcomes[index] = Run(device, order.code, order.uses[index]);
            Check(order, order.uses[index], outcomes[index].output);
            outputs[static_cast<std::uint32_t>(order.uses[index])].push_back(outcomes[index].output);
        }
        const auto hash = [&](std::size_t index) { return outcomes[index].result.spirv.ContentHash(); };
        const auto other = 3u - order.covered - order.covering;
        const auto name = std::string(order.name) + ": ";
        if (shared) {
            Require(hash(order.covered) == hash(order.covering) && outcomes[order.covered].created == 0u, name + UseName(order.uses[order.covered]) + " did not reuse the module and pipeline of " + UseName(order.uses[order.covering]) + ", which serves it");
            Require(hash(other) != hash(order.covering), name + UseName(order.uses[other]) + " shares a module with " + UseName(order.uses[order.covering]) + ", which does not serve it");
        } else {
            Require(hash(0u) != hash(1u) && hash(1u) != hash(2u) && hash(0u) != hash(2u), name + "a configuration shared a module without APS5_SHARED_NULL_SLOTS");
        }
    }
    for (std::uint32_t use = 0; use < outputs.size(); ++use) {
        Require(outputs[use].size() == orders.size() && std::ranges::all_of(outputs[use], [&](const LaneWords& output) { return output == outputs[use].front(); }), std::string(UseName(static_cast<Use>(use))) + ": the results differ between its own module and the module of another configuration that serves it");
    }
}

}

int main() {
    try {
        const auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        CheckOrders(*device);
        std::puts("absent image module tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
