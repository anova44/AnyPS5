#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_EXECUTION_INCLUDE_PREWARMGATE_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_EXECUTION_INCLUDE_PREWARMGATE_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace AgcDriver {

struct PrewarmGate {
    std::uint64_t reserveBytes = std::uint64_t{2048} << 20u;
    std::uint64_t giantBytes = std::uint64_t{1536} << 20u;
    std::uint64_t smallBytes = std::uint64_t{256} << 20u;
    std::uint64_t giantWords = 500000u;
    bool alwaysOne = false;

    [[nodiscard]] bool Giant(std::uint64_t words) const { return words > giantWords; }

    [[nodiscard]] std::uint64_t Estimate(std::uint64_t words) const { return Giant(words) ? giantBytes : smallBytes; }

    [[nodiscard]] bool Admits(std::uint64_t words, std::uint64_t available, std::uint64_t reserved, bool atUseCompiling, std::size_t running) const {
        if (alwaysOne && running == 0u) return true;
        if (available == 0u) return true;
        if (available <= reserved) return false;
        const auto needed = reserveBytes + Estimate(words) * (atUseCompiling && Giant(words) ? 2u : 1u);
        return available - reserved >= needed;
    }

    [[nodiscard]] std::optional<std::size_t> Select(std::span<const std::uint64_t> words, std::uint64_t available, std::uint64_t reserved, bool atUseCompiling, std::size_t running) const {
        for (std::size_t index = 0; index < words.size(); ++index) {
            if (Admits(words[index], available, reserved, atUseCompiling, running)) return index;
        }
        return std::nullopt;
    }
};

[[nodiscard]] constexpr std::uint32_t PrecompileWorkersFor(std::uint32_t hardwareThreads) {
    return std::clamp<std::uint32_t>(hardwareThreads / 4u * 3u + hardwareThreads % 4u * 3u / 4u, 1u, 64u);
}

}

#endif
