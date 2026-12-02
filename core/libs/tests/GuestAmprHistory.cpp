#include "prx/libkernel/include/Api.hpp"
#include "prx/libc/include/Api.hpp"
#include "prx/libSceAmpr/include/Api.hpp"
#include "SceTypes.hpp"
#include "prx/libc/include/FailureReport.hpp"
#include "prx/libc/include/Shutdown.hpp"
#include "prx/libkernel/Apr/include/AmprHistory.hpp"
#include "prx/libkernel/Apr/include/AprCommandBuffer.hpp"
#include "prx/libkernel/DirectMemory/DirectMemory.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

static void RequireAt(bool value, int line, const char* what) {
    if (value) return;
    std::fprintf(stderr, "GuestAmprHistory.cpp:%d: requirement failed: %s\n", line, what);
    std::fflush(stderr);
    std::abort();
}

#define Require(value) RequireAt((value), __LINE__, #value)

namespace {

constexpr std::uint64_t page = 0x4000;
constexpr std::int32_t cpuReadWrite = 0x03;
constexpr std::uint32_t Counter = 9;
constexpr std::size_t FileBytes = 256;

struct Recorder {
    alignas(8) std::array<std::uint8_t, 4096> memory{};
    Apr::CommandBufferObject buffer{};
    std::uint64_t gatherState = 0;
    std::uint64_t scatterState = 0;

    explicit Recorder(bool amm = false) {
        Require(sceAmprCommandBufferConstructor(&buffer) == 0);
        if (amm) Require(sceAmprAmmCommandBufferConstructor(&buffer) == 0);
        else Require(sceAmprAprCommandBufferConstructor(&buffer, &gatherState, &scatterState) == 0);
        Require(sceAmprCommandBufferSetBuffer(&buffer, memory.data(), static_cast<std::uint32_t>(memory.size())) == 0);
    }

    std::uint32_t Offset() const { return sceAmprCommandBufferGetCurrentOffset(&buffer); }
};

std::uint8_t FileByte(std::size_t offset) {
    return static_cast<std::uint8_t>(offset * 13u + 7u);
}

using AmprHistory::Entry;
using AmprHistory::Op;

const Entry* Find(const std::vector<Entry>& entries, const std::function<bool(const Entry&)>& match) {
    const auto found = std::find_if(entries.begin(), entries.end(), match);
    return found == entries.end() ? nullptr : &*found;
}

std::string Captured(const std::function<void()>& print) {
    const auto path = std::filesystem::current_path() / "ampr_history_stderr.txt";
    std::fflush(stderr);
#ifdef _WIN32
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(file != INVALID_HANDLE_VALUE);
    const HANDLE previous = GetStdHandle(STD_ERROR_HANDLE);
    Require(SetStdHandle(STD_ERROR_HANDLE, file) != 0);
    print();
    Require(SetStdHandle(STD_ERROR_HANDLE, previous) != 0);
    CloseHandle(file);
#else
    const int file = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    Require(file >= 0);
    const int previous = ::dup(2);
    Require(previous >= 0 && ::dup2(file, 2) == 2);
    print();
    Require(::dup2(previous, 2) == 2);
    ::close(previous);
    ::close(file);
#endif
    std::ifstream stream(path, std::ios::binary);
    std::ostringstream text;
    text << stream.rdbuf();
    stream.close();
    std::filesystem::remove(path);
    return text.str();
}

#ifdef _WIN32
std::atomic<DWORD> heapTrapThread{0};
std::atomic<std::uint32_t> heapTrapAllocations{0};
decltype(&HeapAlloc) heapAllocOriginal = nullptr;
decltype(&HeapReAlloc) heapReAllocOriginal = nullptr;

LPVOID WINAPI TrappedHeapAlloc(HANDLE heap, DWORD flags, SIZE_T bytes) {
    if (GetCurrentThreadId() == heapTrapThread.load()) heapTrapAllocations.fetch_add(1);
    return heapAllocOriginal(heap, flags, bytes);
}

LPVOID WINAPI TrappedHeapReAlloc(HANDLE heap, DWORD flags, LPVOID block, SIZE_T bytes) {
    if (GetCurrentThreadId() == heapTrapThread.load()) heapTrapAllocations.fetch_add(1);
    return heapReAllocOriginal(heap, flags, block, bytes);
}

void** ImportSlot(HMODULE module, const char* function) {
    auto* base = reinterpret_cast<std::byte*>(module);
    const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const auto& directory = headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (auto* import = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + directory.VirtualAddress); import->Name != 0; ++import) {
        const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + import->OriginalFirstThunk);
        auto* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + import->FirstThunk);
        for (; names->u1.AddressOfData != 0; ++names, ++slots) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            const auto* byName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char*>(byName->Name), function) == 0) return reinterpret_cast<void**>(&slots->u1.Function);
        }
    }
    return nullptr;
}

void ReplaceSlot(void** slot, void* value) {
    DWORD protection = 0;
    Require(VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &protection) != 0);
    *slot = value;
    DWORD ignored = 0;
    Require(VirtualProtect(slot, sizeof(void*), protection, &ignored) != 0);
}

class CrtHeapTrap {
public:
    CrtHeapTrap() {
        const HMODULE runtime = GetModuleHandleW(L"ucrtbase.dll");
        Require(runtime != nullptr);
        allocSlot = ImportSlot(runtime, "HeapAlloc");
        reAllocSlot = ImportSlot(runtime, "HeapReAlloc");
        Require(allocSlot != nullptr && reAllocSlot != nullptr);
        heapAllocOriginal = reinterpret_cast<decltype(&HeapAlloc)>(*allocSlot);
        heapReAllocOriginal = reinterpret_cast<decltype(&HeapReAlloc)>(*reAllocSlot);
        ReplaceSlot(allocSlot, reinterpret_cast<void*>(TrappedHeapAlloc));
        ReplaceSlot(reAllocSlot, reinterpret_cast<void*>(TrappedHeapReAlloc));
    }

    ~CrtHeapTrap() {
        ReplaceSlot(allocSlot, reinterpret_cast<void*>(heapAllocOriginal));
        ReplaceSlot(reAllocSlot, reinterpret_cast<void*>(heapReAllocOriginal));
    }

    CrtHeapTrap(const CrtHeapTrap&) = delete;
    CrtHeapTrap& operator=(const CrtHeapTrap&) = delete;

    std::uint32_t Allocations(const std::function<void()>& action) {
        heapTrapAllocations.store(0);
        heapTrapThread.store(GetCurrentThreadId());
        action();
        heapTrapThread.store(0);
        return heapTrapAllocations.load();
    }

private:
    void** allocSlot = nullptr;
    void** reAllocSlot = nullptr;
};
#endif

int Race() {
    constexpr std::uint8_t RaceCounter = 17;
    constexpr std::uint32_t Rounds = 3000;
    constexpr std::uint32_t Waiters = 6;
    Require(KernelAmprHistoryEnabled_nid_no_patch());
    alignas(8) static std::uint64_t gate = 0;
    alignas(8) static std::array<std::uint64_t, Waiters> done{};
    for (std::uint32_t round = 1; round <= Rounds; ++round) {
        Recorder writer(true);
        Require(sceAmprCommandBufferWaitOnAddress(&writer.buffer, &gate, round, 0, 0) == 0);
        Require(sceAmprCommandBufferWriteCounterOnCompletion(&writer.buffer, RaceCounter, round) == 0);
        std::uint32_t writerId = 0;
        Require(sceAmprAmmSubmitCommandBuffer3(writer.memory.data(), writer.Offset(), 0, &writerId) == 0 && writerId != 0);
        std::array<std::uint32_t, Waiters> readers{};
        for (std::uint32_t waiter = 0; waiter < Waiters; ++waiter) {
            Recorder reader;
            Require(sceAmprCommandBufferWaitOnCounter(&reader.buffer, RaceCounter, round, 0, 0) == 0);
            Require(sceAmprCommandBufferWriteAddressOnCompletion(&reader.buffer, &done[waiter], round) == 0);
            Require(sceKernelAprSubmitCommandBufferAndGetId(&reader.buffer, waiter + 1u, &readers[waiter]) == 0);
        }
        std::atomic_ref<std::uint64_t>(gate).store(round, std::memory_order_release);
        Require(sceAmprAmmWaitCommandBufferCompletion(writerId) == 0);
        for (const auto id : readers) Require(sceKernelAprWaitCommandBuffer(id) == 0);
        for (const auto value : done) Require(value == round);
    }
    const auto entries = AmprHistory::Entries();
    std::vector<std::uint64_t> writtenAt(Rounds + 1, ~std::uint64_t{0});
    for (const auto& entry : entries) {
        if (entry.op == Op::WriteCounter && entry.a == RaceCounter && entry.b >= 1 && entry.b <= Rounds) writtenAt[entry.b] = entry.sequence;
    }
    std::uint32_t passes = 0;
    std::uint32_t pending = 0;
    std::uint32_t early = 0;
    std::uint32_t unmatched = 0;
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    for (const auto& entry : entries) {
        if (entry.op != Op::WaitOnCounter || entry.a != RaceCounter) continue;
        ++passes;
        if (entry.c < 1 || entry.c > Rounds || writtenAt[entry.c] == ~std::uint64_t{0}) {
            ++unmatched;
            continue;
        }
        const bool flagged = (entry.flags & AmprHistory::PendingAmmWrite) != 0;
        const bool before = entry.sequence < writtenAt[entry.c];
        if (flagged) ++pending;
        if (before) ++early;
        if ((flagged || before) && pending + early <= 8) std::fputs(AmprHistory::Line(entry, now).c_str(), stdout);
    }
    std::printf("ampr history race: %u rounds, %u waits passed by an AMM WriteCounter, %u named a queued AMM write, %u sorted before the write, %u without a recorded write\n", Rounds, passes, pending, early, unmatched);
    Require(passes == Rounds * Waiters && unmatched == 0);
    Require(pending == 0 && early == 0);
    std::puts("ampr history race tests passed");
    return 0;
}

struct Outcome {
    std::uint64_t first = 0;
    std::uint64_t second = 0;
    std::uint64_t done = 0;
    std::uint64_t counter = 0;
    std::uint64_t mapped = 0;
    bool readMatches = false;
};

Outcome Run(std::uint32_t& fileId, std::uint64_t& destination, std::uint64_t& window, std::uint32_t& mapsId, std::uint32_t& heldId) {
    const std::filesystem::path directory = "ampr_history";
    std::filesystem::remove_all(directory);
    Require(std::filesystem::create_directory(directory));
    const auto file = directory / "stream.bin";
    {
        std::ofstream stream(file, std::ios::binary);
        for (std::size_t offset = 0; offset < FileBytes; ++offset) stream.put(static_cast<char>(FileByte(offset)));
    }
    const std::string filePath = file.generic_string();
    const char* path = filePath.c_str();
    std::uint64_t size = 0;
    std::uint32_t failed = 0;
    Require(sceKernelAprResolveFilepathsToIdsAndFileSizes(&path, 1, &fileId, &size, &failed) == 0 && size == FileBytes);

    Outcome outcome;
    {
        Recorder preset;
        Require(sceAmprCommandBufferWriteCounterOnCompletion(&preset.buffer, Counter, 5) == 0);
        Require(sceKernelAprSubmitCommandBuffer(&preset.buffer, 0) == 0);
    }
    alignas(8) static std::uint64_t flag = 0;
    alignas(8) static std::uint64_t written = 0;
    flag = 0;
    Recorder held(true);
    Require(sceAmprCommandBufferWaitOnAddress(&held.buffer, &flag, 1, 0, 0) == 0);
    Require(sceAmprCommandBufferWriteCounterOnCompletion(&held.buffer, Counter, 6) == 0);
    Require(sceAmprCommandBufferWriteAddressOnCompletion(&held.buffer, &written, 0x77) == 0);
    Require(sceAmprAmmSubmitCommandBuffer3(held.memory.data(), held.Offset(), 0, &heldId) == 0 && heldId != 0);

    alignas(64) static std::array<std::uint8_t, FileBytes> read{};
    read.fill(0xa5);
    destination = reinterpret_cast<std::uintptr_t>(read.data());
    alignas(8) static std::uint64_t done = 0;
    done = 0;
    {
        Recorder reader;
        Require(sceAmprCommandBufferWaitOnCounter(&reader.buffer, Counter, 5, 0, 0) == 0);
        Require(sceAmprAprCommandBufferReadFile(&reader.buffer, &reader.gatherState, &reader.scatterState, fileId, read.data(), FileBytes, 0) == 0);
        Require(sceAmprCommandBufferWriteAddressOnCompletion(&reader.buffer, &done, 1) == 0);
        Require(sceKernelAprSubmitCommandBuffer(&reader.buffer, 0) == 0);
    }
    outcome.first = done;
    std::atomic_ref<std::uint64_t>(flag).store(1, std::memory_order_release);
    Require(sceAmprAmmWaitCommandBufferCompletion(heldId) == 0);
    {
        Recorder after;
        Require(sceAmprCommandBufferWaitOnCounter(&after.buffer, Counter, 6, 0, 0) == 0);
        Require(sceAmprCommandBufferWriteAddressOnCompletion(&after.buffer, &done, 2) == 0);
        Require(sceKernelAprSubmitCommandBuffer(&after.buffer, 0) == 0);
    }
    outcome.second = done;
    outcome.done = written;
    alignas(8) std::uint64_t counter = 0;
    {
        Recorder copy;
        Require(sceAmprCommandBufferWriteAddressFromCounterOnCompletion(&copy.buffer, &counter, Counter) == 0);
        Require(sceKernelAprSubmitCommandBuffer(&copy.buffer, 0) == 0);
    }
    outcome.counter = counter;
    outcome.readMatches = true;
    for (std::size_t offset = 0; offset < FileBytes; ++offset) outcome.readMatches = outcome.readMatches && read[offset] == FileByte(offset);

    std::uint64_t start = 0;
    std::uint64_t end = 0;
    std::uint64_t multimapStart = 0;
    std::uint64_t multimapEnd = 0;
    Require(sceAmprAmmGetVirtualAddressRanges(&start, &end, &multimapStart, &multimapEnd) == 0);
    const auto directMemory = static_cast<std::int64_t>(sceKernelGetDirectMemorySize());
    std::int64_t direct = -1;
    Require(sceAmprAmmGiveDirectMemory(0, directMemory, 2 * page, page, 0, &direct) == 0 && direct >= 0);
    window = start + 0x200000;
    Recorder maps(true);
    Require(sceAmprAmmCommandBufferMapDirect(&maps.buffer, window, direct, 2 * page, 0, cpuReadWrite) == 0);
    Require(sceAmprAmmSubmitCommandBuffer3(maps.memory.data(), maps.Offset(), 0, &mapsId) == 0 && mapsId != 0);
    Require(sceAmprAmmWaitCommandBufferCompletion(mapsId) == 0);
    *reinterpret_cast<volatile std::uint64_t*>(window) = 0x5151;
    outcome.mapped = *reinterpret_cast<volatile std::uint64_t*>(window);
    std::filesystem::remove_all(directory);
    return outcome;
}

}

int main(int argc, char** argv) {
    const std::string_view mode = argc > 1 ? argv[1] : "";
    if (mode == "race") return Race();
    const bool history = mode == "history";
    Require(history || mode == "unset");
    Require(KernelAmprHistoryEnabled_nid_no_patch() == history);
    std::uint32_t fileId = 0;
    std::uint64_t destination = 0;
    std::uint64_t window = 0;
    std::uint32_t mapsId = 0;
    std::uint32_t heldId = 0;
    const auto outcome = Run(fileId, destination, window, mapsId, heldId);
    std::printf("ampr history outcome: first %llu, second %llu, written 0x%llx, counter %llu, read %s, mapped 0x%llx\n", static_cast<unsigned long long>(outcome.first), static_cast<unsigned long long>(outcome.second), static_cast<unsigned long long>(outcome.done), static_cast<unsigned long long>(outcome.counter), outcome.readMatches ? "matches" : "differs", static_cast<unsigned long long>(outcome.mapped));
    Require(outcome.first == 1 && outcome.second == 2 && outcome.done == 0x77 && outcome.counter == 6 && outcome.readMatches && outcome.mapped == 0x5151);
    if (!history) {
        Require(AmprHistory::Entries().empty() && KernelAmprHistoryText_nid_no_patch(0, ~std::uint64_t{0}, 100).empty() && KernelAmprHistoryNewest_nid_no_patch(100).empty());
        const auto printed = Captured([] { LibcRunFailureReports_nid_no_patch(); });
        Require(printed.find("[ampr history]") == std::string::npos);
        std::puts("ampr history unset tests passed");
        return 0;
    }
    const auto entries = AmprHistory::Entries();
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    for (const auto& entry : entries) std::fputs(AmprHistory::Line(entry, now).c_str(), stdout);
    int failed = 0;
    const auto check = [&](bool passed, const char* what) {
        if (passed) return;
        std::fprintf(stderr, "ampr history: check failed: %s\n", what);
        ++failed;
    };
    for (std::size_t index = 1; index < entries.size(); ++index) check(entries[index].sequence == entries[index - 1].sequence + 1 && entries[index].ns >= entries[index - 1].ns, "entries in sequence and time order");
    const Entry none;
    const auto entryOr = [&](const Entry* entry) -> const Entry& { return entry != nullptr ? *entry : none; };
    const auto* heldSubmit = Find(entries, [&](const Entry& entry) { return entry.op == Op::Submit && entry.id == heldId && (entry.flags & AmprHistory::Amm) != 0; });
    check(heldSubmit != nullptr && (heldSubmit->flags & AmprHistory::Inline) != 0, "the AMM submit, run at once");
    const auto* deferred = Find(entries, [&](const Entry& entry) { return entry.op == Op::WaitDeferred && entry.id == heldId; });
    check(deferred != nullptr && (deferred->flags & AmprHistory::Amm) != 0 && deferred->address != 0 && deferred->b == 0 && deferred->c == 1, "the AMM buffer's wait deferred to its queue");
    const auto* early = Find(entries, [&](const Entry& entry) { return entry.op == Op::WaitOnCounter && entry.a == Counter && entry.c == 5; });
    check(early != nullptr && (early->flags & AmprHistory::Amm) == 0 && early->b == 5, "the APR WaitOnCounter pass before the AMM WriteCounter");
    check(early != nullptr && (early->flags & AmprHistory::PendingAmmWrite) != 0, "the early WaitOnCounter pass names the queued AMM WriteCounter");
    const auto* readFile = Find(entries, [&](const Entry& entry) { return entry.op == Op::ReadFile; });
    check(readFile != nullptr && early != nullptr && readFile->id == early->id && readFile->a == fileId && readFile->b == 0 && readFile->address == destination && readFile->size == FileBytes && readFile->status == 0 && readFile->c == static_cast<std::uint64_t>(Apr::Opcode::ReadFile), "the ReadFile of the APR buffer");
    const auto* writeDone = Find(entries, [&](const Entry& entry) { return entry.op == Op::WriteAddress && early != nullptr && entry.id == early->id; });
    check(writeDone != nullptr && writeDone->b == 1 && writeDone->size == 8, "the WriteAddress of the APR buffer");
    const auto* amm = Find(entries, [&](const Entry& entry) { return entry.op == Op::WriteCounter && entry.a == Counter && entry.b == 6; });
    check(amm != nullptr && amm->id == heldId && (amm->flags & AmprHistory::Amm) != 0 && amm->c == 6 && amm->sequence > entryOr(early).sequence && amm->sequence > entryOr(readFile).sequence, "the AMM WriteCounter after the APR buffer's wait and read");
    const auto* late = Find(entries, [&](const Entry& entry) { return entry.op == Op::WaitOnCounter && entry.a == Counter && entry.c == 6; });
    check(late != nullptr && late->b == 6 && (late->flags & AmprHistory::PendingAmmWrite) == 0 && late->sequence > entryOr(amm).sequence, "the later WaitOnCounter pass without a queued write");
    const auto* heldDone = Find(entries, [&](const Entry& entry) { return entry.op == Op::Complete && entry.id == heldId && (entry.flags & AmprHistory::Amm) != 0; });
    check(heldDone != nullptr && heldDone->status == 0 && heldDone->sequence > entryOr(amm).sequence, "the AMM buffer's completion");
    const auto* map = Find(entries, [&](const Entry& entry) { return entry.op == Op::AmmMapDirect && entry.address == window; });
    check(map != nullptr && map->id == mapsId && map->size == 2 * page, "the AMM map direct command");
    const auto* run = Find(entries, [&](const Entry& entry) { return entry.op == Op::MapRun && entry.address == window; });
    check(run != nullptr && run->id == mapsId && run->size == 2 * page && run->a == entryOr(map).a && run->sequence > entryOr(map).sequence, "the physical run the map direct mapped");
    const auto* windowed = Find(entries, [&](const Entry& entry) { return entry.op == Op::WindowMapDirect && entry.address == window; });
    check(windowed != nullptr && windowed->id == mapsId && (windowed->flags & AmprHistory::InWindow) != 0 && windowed->a != 0 && windowed->b != 0 && windowed->a != windowed->b && windowed->c == entryOr(run).a, "the direct memory map with its old and new backing serial");

    const auto line = early != nullptr ? AmprHistory::Line(*early, early->ns) : std::string();
    check(line.find(" +0.000 ms wait passed on counter 9 value 0x5 compare 0 reference 0x5, a queued AMM buffer still writes that counter in apr buffer ") != std::string::npos, "the early wait's line");
    const auto text = KernelAmprHistoryText_nid_no_patch(window, window + 2 * page, 64);
    std::fputs(text.c_str(), stdout);
    check(text.starts_with("[ampr history] over 0x") && text.find("AMM map direct 0x") != std::string::npos && text.find("map run 0x") != std::string::npos && text.find("direct memory map 0x") != std::string::npos && text.find("submit amm buffer " + std::to_string(mapsId) + " ") != std::string::npos && text.find("complete amm buffer " + std::to_string(mapsId) + " ") != std::string::npos, "the entries over the mapped window with their buffer's submit and completion");
    check(text.find("read file") == std::string::npos && text.find("wait passed on counter") == std::string::npos, "only the window's entries and their buffers' over the window");
    const auto flagAddress = deferred != nullptr ? deferred->address : 0;
    const auto deferredText = KernelAmprHistoryText_nid_no_patch(flagAddress, flagAddress + 8, 64);
    check(flagAddress != 0 && deferredText.find("+0x8: 2 of the ") != std::string::npos && deferredText.find("wait deferred to its queue on address 0x") != std::string::npos, "the window text counts and lists a wait deferred on an address inside it");
    const auto bounded = KernelAmprHistoryText_nid_no_patch(0, ~std::uint64_t{0}, 3);
    check(std::count(bounded.begin(), bounded.end(), '\n') <= 1 + 3 + 3, "the newest bound of the window text");
    Recorder queuedOnly(true);
    Require(sceAmprCommandBufferWriteCounterOnCompletion(&queuedOnly.buffer, 33, 1) == 0);
    constexpr std::uint32_t neverRun = 0xfff00001u;
    AmprHistory::QueueCounterWrites(queuedOnly.memory.data(), queuedOnly.Offset(), neverRun);
    check(AmprHistory::QueuedCounterWrite(33), "a WriteCounter of a submitted AMM buffer is counted as queued");
    AmprHistory::RetireCounterWrites(neverRun);
    check(!AmprHistory::QueuedCounterWrite(33), "a retired AMM buffer's unexecuted WriteCounter is no longer counted as queued");
    check(!AmprHistory::QueuedCounterWrite(Counter), "the executed AMM WriteCounter is no longer counted as queued");
    const auto beforeFailures = AmprHistory::Entries().size();
    check(DoMunmap(nullptr, 0) != 0, "an empty unmap fails");
    const auto afterFailures = AmprHistory::Entries();
    const auto* failedUnmap = afterFailures.size() > beforeFailures ? &afterFailures.back() : nullptr;
    check(failedUnmap != nullptr && failedUnmap->op == Op::WindowUnmap && failedUnmap->status != 0 && (failedUnmap->flags & AmprHistory::Threw) == 0 && AmprHistory::Line(*failedUnmap, failedUnmap->ns).find("direct memory unmap 0x0+0x0 backing serial 0 -> 0 (0x0), failed 0x") != std::string::npos, "a failed direct memory change is recorded with its result");
    std::string failure;
#ifdef _WIN32
    std::uint32_t allocations = 0;
    {
        CrtHeapTrap trap;
        Require(trap.Allocations([] {
            void* volatile block = std::malloc(64);
            std::free(block);
        }) != 0);
        failure = Captured([&] { allocations = trap.Allocations([] { LibcRunFailureReports_nid_no_patch(); }); });
    }
    std::printf("ampr history failure report: %u C runtime heap allocations\n", allocations);
    check(allocations == 0, "the failure report allocates nothing from the C runtime heap");
#else
    failure = Captured([] { LibcRunFailureReports_nid_no_patch(); });
#endif
    std::fputs(failure.c_str(), stdout);
    check(failure.starts_with("[ampr history] failure report: " + std::to_string(afterFailures.size())) && failure.find(" AMPR and direct memory events recorded (APS5_AMPR_HISTORY), the newest ") != std::string::npos && failure.find("wait passed on counter 9 value 0x5") != std::string::npos && failure.find(" ms direct memory unmap 0x0+0x0") != std::string::npos, "the failure report");
    const auto exit = Captured([] { LibcRunShutdown_nid_postfix(); });
    check(exit.find("[ampr history] exit: ") != std::string::npos, "the exit report");
    Require(failed == 0);
    std::puts("ampr history tests passed");
    return 0;
}
