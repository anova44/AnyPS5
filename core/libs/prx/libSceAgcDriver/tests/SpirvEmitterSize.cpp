#include "BdaAbi.hpp"
#include "Recompiler.hpp"
#include "SpirvBackend/SpirvSpecialization.hpp"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <map>
#include <span>
#include <spirv/unified1/spirv.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace ShaderRecompiler;

void Check(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

void SetSwitch(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value != nullptr ? value : "");
#else
    if (value == nullptr) unsetenv(name);
    else setenv(name, value, 1);
#endif
}

SpirvTarget Target() {
    static constexpr std::array<std::uint32_t, 5> capabilities{
        spv::CapabilityInt64, spv::CapabilityPhysicalStorageBufferAddresses, spv::CapabilityStorageBuffer8BitAccess, spv::CapabilityClipDistance, spv::CapabilityInt64Atomics,
    };
    static constexpr std::array<std::string_view, 4> extensions{
        "SPV_EXT_descriptor_indexing", "SPV_KHR_8bit_storage", "SPV_KHR_float_controls", "SPV_KHR_physical_storage_buffer",
    };
    return {0x00401000u, 0x00010300u, 32, BdaAbi::Version, capabilities, extensions, false,
            {1024, 1024, 64}, 1024, 32768, {}, {}};
}

struct Counts {
    std::size_t words = 0;
    std::size_t laneLoads = 0;
    std::map<std::uint32_t, std::size_t> opcodes;

    std::size_t Of(spv::Op opcode) const {
        const auto found = opcodes.find(static_cast<std::uint32_t>(opcode));
        return found == opcodes.end() ? 0u : found->second;
    }
};

Counts Count(std::span<const std::uint32_t> words) {
    Check(words.size() >= 5 && words[0] == spv::MagicNumber, "spirv emitter size: missing SPIR-V module");
    Counts counts;
    counts.words = words.size();
    std::uint32_t lane = 0u;
    for (std::size_t offset = 5; offset < words.size();) {
        const auto count = words[offset] >> spv::WordCountShift;
        Check(count != 0 && count <= words.size() - offset, "spirv emitter size: malformed SPIR-V instruction");
        const auto opcode = words[offset] & spv::OpCodeMask;
        ++counts.opcodes[opcode];
        if (opcode == spv::OpDecorate && count == 4u && words[offset + 2] == spv::DecorationBuiltIn && words[offset + 3] == spv::BuiltInSubgroupLocalInvocationId) lane = words[offset + 1];
        if (opcode == spv::OpLoad && count >= 4u && lane != 0u && words[offset + 3] == lane) ++counts.laneLoads;
        offset += count;
    }
    return counts;
}

void Mubuf(std::vector<std::uint32_t>& code, std::uint32_t op, bool offen, std::uint32_t offset, std::uint32_t vaddr, std::uint32_t vdata, std::uint32_t resource) {
    code.push_back(0xe0000000u | (op << 18u) | (offen ? 0x1000u : 0u) | offset);
    code.push_back((0x80u << 24u) | (resource / 4u << 16u) | (vdata << 8u) | vaddr);
}

Counts Compile(const std::vector<std::uint32_t>& code) {
    const std::span<const std::uint32_t> words(code);
    const std::array<MemoryRegion, 1> memory{{{reinterpret_cast<std::uintptr_t>(code.data()), std::as_bytes(words)}}};
    const std::array<std::uint32_t, 16> userData{
        0u, 0u, 0u, 0u,
        0x10000000u, 0u, 0x1000u, 0x31016facu,
        0x20000000u, 0u, 0x1000u, 0x31016facu,
        0x30000000u, 0u, 0x1000u, 0x31016facu,
    };
    RecompileRequest request{};
    request.shader = {ShaderStage::Compute, reinterpret_cast<std::uintptr_t>(code.data()), words, 0, {}};
    request.target = Target();
    request.layout = {0, 0, 0, 128};
    request.context.waveSize = 32;
    request.context.userDataBaseRegister = 0;
    request.context.userData = userData;
    request.context.compute = ShaderComputeStageInfo{{32u, 1u, 1u}, 0u, {false, false, false}, false, 1u};
    request.context.memory = memory;
    request.useCache = false;
    return Count(Recompile(request).spirv.Words());
}

std::pair<Counts, Counts> Both(const char* name, const std::vector<std::uint32_t>& code) {
    SetSwitch(name, nullptr);
    const auto on = Compile(code);
    SetSwitch(name, "0");
    const auto off = Compile(code);
    SetSwitch(name, nullptr);
    return {on, off};
}

std::string Words(const Counts& on, const Counts& off) {
    return std::to_string(on.words) + " words, " + std::to_string(off.words) + " with the switch at 0";
}

void HoistedBufferTerms() {
    std::vector<std::uint32_t> code;
    for (std::uint32_t load = 0; load < 3u; ++load) Mubuf(code, 12u, false, load * 4u, 0u, 10u + load, 4u);
    code.push_back(0xbf8c3f70u);
    for (std::uint32_t store = 0; store < 3u; ++store) Mubuf(code, 28u, false, store * 4u, 0u, 10u + store, 8u);
    code.push_back(0xbf810000u);
    const auto [on, off] = Both("APS5_SPIRV_HOIST_BUFFER_TERMS", code);
    const std::size_t guardedLengths = SpirvValueNumbering() ? 4u : 6u;
    Check(off.Of(spv::OpArrayLength) == guardedLengths, "hoisted buffer terms: with the switch at 0, three loads and three stores emitted " + std::to_string(off.Of(spv::OpArrayLength)) + " OpArrayLength, expected " + std::to_string(guardedLengths) + " (one inside each access, and value numbering keeps only the first of the loads' dominated ones)");
    Check(on.Of(spv::OpArrayLength) == 2u, "hoisted buffer terms: three loads from one V# and three stores to another emitted " + std::to_string(on.Of(spv::OpArrayLength)) + " OpArrayLength, expected one per V#");
    Check(on.Of(spv::OpAccessChain) < off.Of(spv::OpAccessChain), "hoisted buffer terms: the buffer element pointers were not shared (" + std::to_string(on.Of(spv::OpAccessChain)) + " access chains, " + std::to_string(off.Of(spv::OpAccessChain)) + " with the switch at 0)");
    Check(on.words < off.words, "hoisted buffer terms: the module did not shrink (" + Words(on, off) + ")");
    Check(on.Of(spv::OpStore) == off.Of(spv::OpStore) && on.Of(spv::OpAtomicCompareExchange) == off.Of(spv::OpAtomicCompareExchange), "hoisted buffer terms: the stores changed");
    std::printf("hoisted buffer terms: %s\n", Words(on, off).c_str());
}

void LaneIdOnce() {
    std::vector<std::uint32_t> code;
    for (std::uint32_t mask = 0; mask < 3u; ++mask) {
        code.push_back(0xd5010000u | (10u + mask));
        code.push_back(0x00000300u | (0x81u << 9u) | ((4u + mask) << 18u));
    }
    for (std::uint32_t store = 0; store < 3u; ++store) Mubuf(code, 28u, false, store * 4u, 0u, 10u + store, 8u);
    code.push_back(0xbf810000u);
    const auto [on, off] = Both("APS5_SPIRV_LANE_ID_ONCE", code);
    Check(on.laneLoads == 1u, "lane id once: the subgroup invocation id was loaded " + std::to_string(on.laneLoads) + " times, expected once ahead of the first block");
    if (SpirvValueNumbering()) {
        Check(off.laneLoads == on.laneLoads, "lane id once: with the switch at 0 and value numbering on, the lane id was loaded " + std::to_string(off.laneLoads) + " times, expected the dominated reloads numbered as the first load");
    } else {
        Check(off.laneLoads > on.laneLoads, "lane id once: with the switch at 0 the lane id was loaded " + std::to_string(off.laneLoads) + " times, expected one load per use");
    }
    Check(on.Of(spv::OpBitwiseAnd) < off.Of(spv::OpBitwiseAnd), "lane id once: lane masks of a wave32 program on a 32-wide subgroup still masked the lane id with 31 (" + std::to_string(on.Of(spv::OpBitwiseAnd)) + " ands, " + std::to_string(off.Of(spv::OpBitwiseAnd)) + " with the switch at 0)");
    Check(on.words < off.words, "lane id once: the module did not shrink (" + Words(on, off) + ")");
    std::printf("lane id once: %s\n", Words(on, off).c_str());
}

void EmitPeepholes() {
    std::vector<std::uint32_t> code;
    for (std::uint32_t load = 0; load < 3u; ++load) Mubuf(code, 12u, false, load * 4u, 0u, 10u + load, 4u);
    code.push_back(0xbf8c3f70u);
    for (std::uint32_t store = 0; store < 3u; ++store) Mubuf(code, 28u, false, store * 4u, 0u, 10u + store, 8u);
    code.push_back(0xbf810000u);
    const auto [on, off] = Both("APS5_SPIRV_EMIT_PEEPHOLES", code);
    Check(on.Of(spv::OpULessThanEqual) < off.Of(spv::OpULessThanEqual), "emit peepholes: accesses with a zero soffset still compared 0 <= records (" + std::to_string(on.Of(spv::OpULessThanEqual)) + " unsigned compares, " + std::to_string(off.Of(spv::OpULessThanEqual)) + " with the switch at 0)");
    Check(on.Of(spv::OpBitwiseAnd) < off.Of(spv::OpBitwiseAnd), "emit peepholes: dword loads still masked their value with 0xffffffff (" + std::to_string(on.Of(spv::OpBitwiseAnd)) + " ands, " + std::to_string(off.Of(spv::OpBitwiseAnd)) + " with the switch at 0)");
    Check(on.words < off.words, "emit peepholes: the module did not shrink (" + Words(on, off) + ")");
    Check(on.Of(spv::OpStore) == off.Of(spv::OpStore) && on.Of(spv::OpAtomicCompareExchange) == off.Of(spv::OpAtomicCompareExchange), "emit peepholes: the stores changed");
    std::printf("emit peepholes: %s\n", Words(on, off).c_str());
}

}

int main() {
    try {
        HoistedBufferTerms();
        EmitPeepholes();
        LaneIdOnce();
        std::puts("spirv emitter size tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
