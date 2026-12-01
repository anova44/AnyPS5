#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Execution/include/Recipe.hpp"
#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/ShaderResources.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "prx/libc/include/GuestArena.hpp"
#include "prx/libc/include/GuestWriteWatch.hpp"
#include "Recompiler.hpp"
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
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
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
constexpr std::uint32_t Threads = 32;
constexpr std::uint32_t InputValue = 0x1234abcdu;
constexpr std::uint32_t FirstWord = 0x5eed0001u;
constexpr std::uint32_t SecondWord = 0x5eed0002u;
constexpr std::size_t Unit = 65536;
constexpr std::size_t InputOffset = 0;
constexpr std::size_t OutputOffset = 256;

alignas(256) constexpr std::array<std::uint32_t, 10> CopyCode{
    0x7e000280, 0xe0301000, 0x80000100, 0x7e040208, 0xbf8c3f70, 0xe0701000, 0x80010100, 0xe0701004,
    0x80010200, 0xbf810000,
};

class Block {
public:
    Block() {
#ifdef _WIN32
        data = static_cast<std::byte*>(GuestArena::GuestArenaAllocate_nid_postfix(Unit, Unit));
        Require(data != nullptr, "cannot reserve recipe test memory");
        GuestArena::GuestArenaCommit_nid_postfix(data, Unit, PAGE_READWRITE, Unit);
#else
        void* raw = mmap(nullptr, 2 * Unit, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        Require(raw != MAP_FAILED, "cannot map recipe test memory");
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
    std::uint64_t Address(std::size_t offset) const { return reinterpret_cast<std::uintptr_t>(data + offset); }
    std::uint32_t Word(std::size_t offset) const {
        std::uint32_t value = 0;
        std::memcpy(&value, data + offset, sizeof(value));
        return value;
    }

private:
    std::byte* data = nullptr;
};

ShaderRecompiler::RecompileResult Compile(const AgcDriver::VulkanDevice& device, std::uint64_t address, const Block& block) {
    const std::span<const std::uint32_t> code(CopyCode);
    const std::array<ShaderRecompiler::MemoryRegion, 1> memory{{{address, std::as_bytes(code)}}};
    const auto input = BufferDescriptor(block.Pointer(InputOffset), sizeof(std::uint32_t));
    const auto output = BufferDescriptor(block.Pointer(OutputOffset), 2 * sizeof(std::uint32_t));
    std::vector<std::uint32_t> userData(input.begin(), input.end());
    userData.insert(userData.end(), output.begin(), output.end());
    userData.push_back(FirstWord);
    const ShaderRecompiler::ShaderComputeStageInfo compute{{Threads, 1, 1}, 0, {false, false, false}, false, 1};
    ShaderRecompiler::RecompileRequest request{
        {ShaderStage::Compute, address, code, 0, {}},
        {32, 0, userData, compute, std::nullopt, std::nullopt, memory},
        device.Target(),
        {0, 0, 0, 0}
    };
    request.useCache = false;
    return ShaderRecompiler::Recompile(request);
}

ShaderRecompiler::RecompileResult WithDataWord(const ShaderRecompiler::RecompileResult& result, std::uint32_t word) {
    auto changed = result;
    std::size_t replaced = 0;
    for (auto& binding : changed.bindings) {
        if (binding.role != ShaderRecompiler::DescriptorRole::ShaderData && binding.role != ShaderRecompiler::DescriptorRole::FlattenedSrt) continue;
        for (auto& value : binding.guestDescriptor) {
            if (value != FirstWord) continue;
            value = word;
            ++replaced;
        }
    }
    Require(replaced == 1, "the user data word is not exactly one data word of the program's shader data binding");
    return changed;
}

void CheckOutput(const Block& block, std::uint32_t word, const char* what) {
    const auto copied = block.Word(OutputOffset);
    const auto stored = block.Word(OutputOffset + sizeof(std::uint32_t));
    std::printf("%s: output %08x %08x\n", what, copied, stored);
    Require(copied == InputValue && stored == word, std::string(what) + " did not copy the input and store the dispatch's data word");
}

void Run(AgcDriver::VulkanDevice& device, const Block& block, std::uint64_t address, bool noted) {
    const auto first = Compile(device, address, block);
    const auto second = WithDataWord(first, SecondWord);
    std::memset(block.Pointer(OutputOffset), 0, 2 * sizeof(std::uint32_t));
    std::shared_ptr<const AgcDriver::Recipe> recipe;
    device.Dispatch(first, 1, 1, 1, {}, address, nullptr, &recipe);
    device.WaitIdle();
    CheckOutput(block, FirstWord, "the first dispatch");
    Require(recipe != nullptr, "a dispatch over host-imported guest buffers produced no recipe");
    const auto owner = recipe->templateRef.lock();
    Require(owner != nullptr, "the recipe's template is gone right after its dispatch");
    Require(owner->WritesOverlap(block.Address(InputOffset), sizeof(std::uint32_t)) == noted, "a read-only buffer element was noted as written for a program APS5_ALL_BUFFERS_WRITTEN does not select, or not noted for one it selects");
    Require(owner->WritesOverlap(block.Address(OutputOffset), 2 * sizeof(std::uint32_t)), "the stored buffer element was not noted as written");
    const std::pair<const ShaderRecompiler::RecompileResult*, bool> hits[] = {{&second, true}, {&first, false}};
    for (const auto& [shader, byWords] : hits) {
        const auto hit = device.PrepareRecipe(recipe, false);
        Require(hit != nullptr, "the recipe did not keep its template and pipeline objects");
        AgcDriver::VulkanDevice::IndirectOutcome outcome{};
        auto recorded = AgcDriver::RecipeOutcome::Rebuild;
        {
            std::lock_guard lock(AgcDriver::GuestMemory::GpuMutex());
            recorded = device.DispatchRecipe(*shader, 1, 1, 1, 0, address, hit, outcome, nullptr, byWords);
        }
        Require(recorded == AgcDriver::RecipeOutcome::Recorded, "a recipe hit over an unchanged template asked for a rebuild");
        device.WaitIdle();
        CheckOutput(block, byWords ? SecondWord : FirstWord, byWords ? "a recipe hit refreshing the template's data by words" : "a recipe hit refreshing the template's data by hash");
    }
    Require(owner->WritesOverlap(block.Address(InputOffset), sizeof(std::uint32_t)) == noted, "the recipe hits changed which buffer elements the template notes as written");
    std::printf("program 0x%llx: input element %s, two recipe data refreshes recorded\n", static_cast<unsigned long long>(address), noted ? "noted as written" : "read-only");
}

}

int main(int argc, char** argv) {
    try {
        const std::string_view mode = argc == 2 ? std::string_view(argv[1]) : std::string_view("--none");
        Require(mode == "--none" || mode == "--listed" || mode == "--every", "usage: [--none | --listed | --every]");
        Require((std::getenv("APS5_ALL_BUFFERS_WRITTEN") == nullptr) == (mode == "--none"), "APS5_ALL_BUFFERS_WRITTEN does not match the test mode");
        Block block;
        const auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        if (AgcDriver::VulkanDeviceTestAccess::ContextOf(*device).hostImportAlignment == 0) {
            std::puts("skipped, host imports are unavailable");
            return VulkanTestSkipped;
        }
        const std::uint32_t input = InputValue;
        std::memcpy(block.Pointer(InputOffset), &input, sizeof(input));
        Run(*device, block, ListedAddress, mode != "--none");
        Run(*device, block, UnlistedAddress, mode == "--every");
        std::puts("all buffers written recipe tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
