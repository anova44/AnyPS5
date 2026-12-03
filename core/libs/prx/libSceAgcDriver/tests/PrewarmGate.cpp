#include "prx/libSceAgcDriver/Execution/include/PrewarmGate.hpp"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

void Check(bool condition, const char* reason) {
    if (condition) return;
    std::fprintf(stderr, "FAIL: %s\n", reason);
    std::exit(1);
}

constexpr std::uint64_t MiB = std::uint64_t{1} << 20u;

}

int main() {
    AgcDriver::PrewarmGate gate;
    gate.reserveBytes = 2048u * MiB;
    gate.giantBytes = 1536u * MiB;
    gate.smallBytes = 256u * MiB;
    gate.giantWords = 500000u;
    constexpr std::uint64_t Giant = 900000u;
    constexpr std::uint64_t Small = 40000u;
    Check(gate.Estimate(Giant) == 1536u * MiB && gate.Estimate(Small) == 256u * MiB && gate.Estimate(500000u) == 256u * MiB, "the estimate does not split at the giant word count");
    Check(gate.Admits(Small, (2048u + 256u) * MiB, 0u, false, 0u) && !gate.Admits(Small, (2048u + 256u) * MiB - 1u, 0u, false, 0u), "a small job is not admitted exactly at the reserve plus its estimate");
    Check(gate.Admits(Giant, (2048u + 1536u) * MiB, 0u, false, 0u) && !gate.Admits(Giant, (2048u + 1536u) * MiB - 1u, 0u, false, 0u), "a giant is not admitted exactly at the reserve plus its estimate");
    Check(!gate.Admits(Giant, (2048u + 1536u) * MiB, 0u, true, 0u) && gate.Admits(Giant, (2048u + 2u * 1536u) * MiB, 0u, true, 0u), "a giant is not held to twice its estimate while a compile is waited for at use");
    Check(gate.Admits(Small, (2048u + 256u) * MiB, 0u, true, 0u), "a small job is held to twice its estimate while a compile is waited for at use");
    Check(!gate.Admits(Small, (2048u + 256u + 1536u) * MiB - 1u, 1536u * MiB, false, 1u) && gate.Admits(Small, (2048u + 256u + 1536u) * MiB, 1536u * MiB, false, 1u), "a running job's reservation is not taken from the free memory");
    Check(!gate.Admits(Small, 100u * MiB, 200u * MiB, false, 1u), "a job was admitted while the reservations exceed the free memory");
    Check(gate.Admits(Giant, 0u, 4096u * MiB, true, 3u), "unknown free memory held a job back");
    const std::array<std::uint64_t, 3> words{Giant, Small, Giant};
    Check(gate.Select(words, (2048u + 1024u) * MiB, 0u, false, 0u) == std::optional<std::size_t>(1u), "a gated giant held back the small job behind it");
    Check(gate.Select(words, (2048u + 1536u) * MiB, 0u, false, 0u) == std::optional<std::size_t>(0u), "the first admitted job in order was not taken");
    Check(!gate.Select(words, 1024u * MiB, 0u, false, 0u).has_value(), "a job was taken below the reserve");
    gate.alwaysOne = true;
    Check(gate.Select(words, 1024u * MiB, 0u, false, 0u) == std::optional<std::size_t>(0u) && !gate.Select(words, 1024u * MiB, 1536u * MiB, false, 1u).has_value(), "with one job always admitted, the first job was not taken while nothing runs, or a second was taken");
    Check(AgcDriver::PrecompileWorkersFor(0u) == 1u && AgcDriver::PrecompileWorkersFor(1u) == 1u && AgcDriver::PrecompileWorkersFor(2u) == 1u, "a machine with fewer than two hardware threads, or an unknown count, did not get one precompile worker");
    Check(AgcDriver::PrecompileWorkersFor(4u) == 3u && AgcDriver::PrecompileWorkersFor(8u) == 6u && AgcDriver::PrecompileWorkersFor(16u) == 12u && AgcDriver::PrecompileWorkersFor(6u) == 4u, "the precompile default is not three quarters of the hardware threads");
    Check(AgcDriver::PrecompileWorkersFor(128u) == 64u && AgcDriver::PrecompileWorkersFor(0xffffffffu) == 64u, "the precompile default is not capped at the 64 workers --workers accepts");
    std::puts("prewarm gate: reserve and estimates, the at-use doubling for giants, reservations, unknown memory, order and the precompile worker default");
    return 0;
}
