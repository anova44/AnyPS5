#include "prx/libSceAgcDriver/Graphics/include/Draw.hpp"
#include "Recompiler.hpp"
#include "VulkanTestDevice.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <map>
#include <span>
#include <spirv/unified1/spirv.hpp>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using AgcDriver::Graphics::Require;
using namespace ShaderRecompiler;

struct alignas(4096) GuestData {
    std::array<std::array<std::uint32_t, 8>, 4> heap{};
    std::array<std::uint32_t, 12> material{};
    std::array<std::uint32_t, 16> srt{};
    std::array<std::uint32_t, 64> output{};
};

alignas(256) std::array<std::array<std::uint32_t, 64>, 2> textures{};
std::array<GuestData, 8> guest;
constexpr std::array<std::uint32_t, 23> code{0xbf068002u, 0xbf850013u, 0xf4080100u, 0xfa000000u, 0xf4080200u, 0xfa000010u, 0xf4080300u, 0xfa000020u, 0xf4080700u, 0xfa000030u, 0x7e200500u, 0x93109010u, 0xf4200406u, 0x20000004u, 0x8f108510u, 0xf42c0502u, 0x20000000u, 0xf09c0f08u, 0x00450000u, 0xe0700000u, 0x80070000u, 0xbf810000u, 0xbf800000u};

std::array<std::uint32_t, 4> Buffer(const void* pointer, std::uint32_t stride, std::uint32_t records) {
    const auto address = reinterpret_cast<std::uintptr_t>(pointer);
    return {static_cast<std::uint32_t>(address), static_cast<std::uint32_t>(address >> 32u) | (stride << 16u), records, stride == 0u ? 0x31016facu : 0x01016facu};
}

void SetSwitch(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value != nullptr ? value : "");
#else
    if (value == nullptr) unsetenv(name);
    else setenv(name, value, 1);
#endif
}

struct Outcome {
    std::vector<std::uint32_t> outputs;
    std::map<std::uint32_t, std::size_t> opcodes;
    std::size_t words = 0;
    bool heap = false;

    std::size_t Of(spv::Op opcode) const {
        const auto found = opcodes.find(static_cast<std::uint32_t>(opcode));
        return found == opcodes.end() ? 0u : found->second;
    }
};

void Count(Outcome& outcome, std::span<const std::uint32_t> words) {
    Require(words.size() >= 5u && words[0] == spv::MagicNumber, "bindless emitter shapes: missing SPIR-V module");
    outcome.words = words.size();
    for (std::size_t offset = 5u; offset < words.size();) {
        const auto count = words[offset] >> spv::WordCountShift;
        Require(count != 0u && count <= words.size() - offset, "bindless emitter shapes: malformed SPIR-V instruction");
        ++outcome.opcodes[words[offset] & spv::OpCodeMask];
        offset += count;
    }
}

Outcome Run(AgcDriver::VulkanDevice& device) {
    textures[0].fill(0x40000000u);
    textures[1].fill(0x40400000u);
    const auto threads = std::min(32u, device.Target().subgroupSize);
    Outcome outcome;
    for (std::uint32_t iteration = 0u; iteration < guest.size(); ++iteration) {
        auto& data = guest[iteration];
        data = GuestData{};
        const auto table = Buffer(data.heap.data(), 32u, 4u);
        const auto material = Buffer(data.material.data(), 16u, 3u);
        std::copy(table.begin(), table.end(), data.srt.begin());
        std::copy(material.begin(), material.end(), data.srt.begin() + 8u);
        const auto srtAddress = reinterpret_cast<std::uintptr_t>(data.srt.data());
        const std::array<std::uint32_t, 3> userData{static_cast<std::uint32_t>(srtAddress), static_cast<std::uint32_t>(srtAddress >> 32u), iteration % 6u == 0u ? 0u : 1u};
        const std::array regions{MemoryRegion{reinterpret_cast<std::uintptr_t>(&data), std::as_bytes(std::span(&data, 1u))}};
        const auto key = iteration % 4u;
        if (key < 2u) {
            for (std::uint32_t texture = 0u; texture < textures.size(); ++texture) {
                const auto address = reinterpret_cast<std::uintptr_t>(textures[texture].data());
                data.heap[texture] = {static_cast<std::uint32_t>(address >> 8u), static_cast<std::uint32_t>(address >> 40u) | ((texture == 0u ? 20u : 22u) << 20u) | (3u << 30u), 7u, 0x90000facu, 0u, 0u, 0u, 0u};
            }
        }
        data.material[1] = key == 3u ? 0xffffffffu : key;
        data.material[5] = 0u;
        data.material[9] = 1u;
        data.output.fill(0xdeadbeefu);
        const auto output = Buffer(data.output.data(), 0u, 256u);
        std::copy(output.begin(), output.end(), data.srt.begin() + 12u);
        const ShaderComputeStageInfo compute{{threads, 1u, 1u}, 0u, {false, false, false}, false, 1u};
        RecompileRequest request{{ShaderStage::Compute, reinterpret_cast<std::uintptr_t>(code.data()), code, 0u, {}}, {32u, 0u, userData, compute, std::nullopt, std::nullopt, regions}, device.Target(), {0u, 0u, 0u, 128u}};
        request.useCache = false;
        const auto shader = Recompile(request);
        if (iteration == 0u) {
            Count(outcome, shader.spirv.Words());
            outcome.heap = shader.bindlessHeap;
        }
        device.Dispatch(shader, 1u, 1u, 1u);
        device.SubmitRecorded(false);
    }
    device.WaitIdle();
    for (std::uint32_t iteration = 0u; iteration < guest.size(); ++iteration) {
        const auto expected = iteration % 6u == 0u ? 0xdeadbeefu : iteration % 4u < 2u ? textures[iteration % 2u][0] : 0u;
        Require(guest[iteration].output[0] == expected, "bindless emitter shapes: the sampled value at " + std::to_string(iteration) + " is " + std::to_string(guest[iteration].output[0]) + ", expected " + std::to_string(expected));
        outcome.outputs.insert(outcome.outputs.end(), guest[iteration].output.begin(), guest[iteration].output.end());
    }
    return outcome;
}

std::pair<Outcome, Outcome> Both(AgcDriver::VulkanDevice& device, const char* name) {
    SetSwitch(name, nullptr);
    auto on = Run(device);
    SetSwitch(name, "0");
    auto off = Run(device);
    SetSwitch(name, nullptr);
    Require(on.outputs == off.outputs, std::string("bindless emitter shapes: the outputs differ between the default and ") + name + "=0");
    return {std::move(on), std::move(off)};
}

std::string Shapes(const Outcome& on, const Outcome& off, spv::Op opcode) {
    return std::to_string(on.Of(opcode)) + " by default, " + std::to_string(off.Of(opcode)) + " with the switch at 0";
}

void UniformProbes(AgcDriver::VulkanDevice& device) {
    const auto [on, off] = Both(device, "APS5_SPIRV_UNIFORM_BINDLESS_PROBES");
    if (!on.heap) return;
    Require(on.Of(spv::OpGroupNonUniformBallot) < off.Of(spv::OpGroupNonUniformBallot), "uniform bindless probes: a probe of SGPR descriptors kept its uniformity ballot (" + Shapes(on, off, spv::OpGroupNonUniformBallot) + ")");
    Require(on.Of(spv::OpGroupNonUniformBroadcastFirst) < off.Of(spv::OpGroupNonUniformBroadcastFirst), "uniform bindless probes: a probe of SGPR descriptors kept its comparisons with the first lane (" + Shapes(on, off, spv::OpGroupNonUniformBroadcastFirst) + ")");
    Require(on.Of(spv::OpGroupNonUniformElect) == off.Of(spv::OpGroupNonUniformElect) && on.Of(spv::OpFunctionCall) == off.Of(spv::OpFunctionCall), "uniform bindless probes: the elected lookups changed");
    Require(on.words < off.words, "uniform bindless probes: the module did not shrink (" + std::to_string(on.words) + " words, " + std::to_string(off.words) + " with the switch at 0)");
}

void MergedImageModes(AgcDriver::VulkanDevice& device) {
    const auto [on, off] = Both(device, "APS5_SPIRV_MERGE_IMAGE_MODES");
    Require(on.Of(spv::OpImageSampleExplicitLod) < off.Of(spv::OpImageSampleExplicitLod), "merged image modes: the packed integer conversion modes of a sampled table image still sampled once each (" + Shapes(on, off, spv::OpImageSampleExplicitLod) + ")");
    Require(on.Of(spv::OpCompositeConstruct) < off.Of(spv::OpCompositeConstruct), "merged image modes: the converted components were packed into a vector once per output component (" + Shapes(on, off, spv::OpCompositeConstruct) + ")");
    Require(on.words < off.words, "merged image modes: the module did not shrink (" + std::to_string(on.words) + " words, " + std::to_string(off.words) + " with the switch at 0)");
}

}

int main() {
    try {
        SetSwitch("APS5_BINDLESS_IMAGES", "1");
        const auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        if (!device->BindlessImagesEnabled()) {
            std::cout << "bindless emitter shapes: skipped, the device lacks the descriptor indexing features for the bindless descriptor heap\n";
            return VulkanTestSkipped;
        }
        UniformProbes(*device);
        MergedImageModes(*device);
        std::cout << "bindless emitter shapes tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
