#include "prx/libkernel/Apr/include/AmprHistory.hpp"
#include "prx/libkernel/Apr/include/AprCommandBuffer.hpp"
#include "prx/libc/include/FailureReport.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "prx/libc/include/GuestArena.hpp"
#include "prx/libc/include/Shutdown.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <unistd.h>
#endif

namespace AmprHistory {

namespace {

std::int64_t now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Ring {
    std::mutex mutex;
    std::unique_ptr<Entry[]> entries;
    std::uint64_t recorded = 0;
};

Ring& ring() {
    static auto* value = new Ring;
    return *value;
}

std::array<std::atomic<std::int32_t>, Counters> queuedWrites{};

struct QueuedByBuffer {
    std::mutex mutex;
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> counters;
};

QueuedByBuffer& queuedByBuffer() {
    static auto* value = new QueuedByBuffer;
    return *value;
}

void releaseQueued(std::uint32_t counter) {
    auto& pending = queuedWrites[counter % Counters];
    auto value = pending.load(std::memory_order_relaxed);
    while (value > 0 && !pending.compare_exchange_weak(value, value - 1, std::memory_order_relaxed)) {}
}

thread_local bool t_amm = false;
thread_local std::uint32_t t_id = 0;

bool writeText(const char* text, std::size_t length) {
#ifdef _WIN32
    const HANDLE handle = GetStdHandle(STD_ERROR_HANDLE);
    if (handle == nullptr || handle == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    return WriteFile(handle, text, static_cast<DWORD>(length), &written, nullptr) != 0 && written == length;
#else
    while (length != 0) {
        const auto written = ::write(2, text, length);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return false;
        text += written;
        length -= static_cast<std::size_t>(written);
    }
    return true;
#endif
}

bool addressed(const Entry& entry) {
    switch (entry.op) {
        case Op::Submit:
        case Op::Complete:
        case Op::WaitOnCounter:
        case Op::WriteCounter:
        case Op::Count:
            return false;
        case Op::WaitDeferred:
            return entry.address != 0;
        default:
            return true;
    }
}

int relativeMs(std::int64_t ns, std::int64_t at, char* out, std::size_t capacity) {
    const auto delta = ns - at;
    const auto micros = static_cast<unsigned long long>(delta < 0 ? -delta : delta) / 1000ull;
    return std::snprintf(out, capacity, "%c%llu.%03llu ms", delta < 0 ? '-' : '+', micros / 1000ull, micros % 1000ull);
}

std::uint64_t serialAt(std::uint64_t address) {
    if (address == 0) return 0;
    const auto range = GuestAllocations::GuestAllocationsLookup_nid_postfix(static_cast<std::uintptr_t>(address), false);
    return range != nullptr ? range->backingSerial : 0;
}

bool inMapperWindow(std::uint64_t address, std::size_t bytes) {
    std::uintptr_t base = 0;
    std::size_t windowBytes = 0;
    int error = 0;
    GuestArena::GuestArenaMapperWindow_nid_no_patch(&base, &windowBytes, &error);
    return base != 0 && address >= base && bytes <= windowBytes && address - base <= windowBytes - bytes;
}

void format(const Entry& entry, std::int64_t at, char* out, std::size_t capacity) {
    const char* kind = (entry.flags & Amm) != 0 ? "amm" : "apr";
    char where[48] = "";
    if (entry.id != 0 && entry.op != Op::Submit && entry.op != Op::Complete) std::snprintf(where, sizeof(where), " in %s buffer %u", kind, entry.id);
    char detail[320];
    const auto range = [&](const char* name) {
        std::snprintf(detail, sizeof(detail), "%s 0x%llx+0x%llx", name, static_cast<unsigned long long>(entry.address), static_cast<unsigned long long>(entry.size));
    };
    switch (entry.op) {
        case Op::Submit:
            std::snprintf(detail, sizeof(detail), "submit %s buffer %u priority %llu, 0x%llx bytes, %s (queue %s, %llu pending before it)", kind, entry.id, static_cast<unsigned long long>(entry.a), static_cast<unsigned long long>(entry.size), (entry.flags & Inline) != 0 ? "run at once" : "queued", (entry.flags & Running) != 0 ? "running" : "idle", static_cast<unsigned long long>(entry.b));
            break;
        case Op::Complete:
            std::snprintf(detail, sizeof(detail), "complete %s buffer %u status 0x%x", kind, entry.id, static_cast<unsigned>(entry.status));
            break;
        case Op::ReadFile:
            std::snprintf(detail, sizeof(detail), "read file %llu offset 0x%llx into 0x%llx+0x%llx (opcode %llu) status 0x%x", static_cast<unsigned long long>(entry.a), static_cast<unsigned long long>(entry.b), static_cast<unsigned long long>(entry.address), static_cast<unsigned long long>(entry.size), static_cast<unsigned long long>(entry.c), static_cast<unsigned>(entry.status));
            break;
        case Op::WaitOnCounter:
        case Op::WaitDeferred:
            if (entry.address != 0) std::snprintf(detail, sizeof(detail), "%s address 0x%llx value 0x%llx compare %d reference 0x%llx", entry.op == Op::WaitDeferred ? "wait deferred to its queue on" : "wait passed on", static_cast<unsigned long long>(entry.address), static_cast<unsigned long long>(entry.b), static_cast<int>(entry.status), static_cast<unsigned long long>(entry.c));
            else std::snprintf(detail, sizeof(detail), "%s counter %llu value 0x%llx compare %d reference 0x%llx%s%s", entry.op == Op::WaitDeferred ? "wait deferred to its queue on" : "wait passed on", static_cast<unsigned long long>(entry.a), static_cast<unsigned long long>(entry.b), static_cast<int>(entry.status), static_cast<unsigned long long>(entry.c), (entry.flags & Waited) != 0 ? ", after waiting" : "", (entry.flags & PendingAmmWrite) != 0 ? ", a queued AMM buffer still writes that counter" : "");
            break;
        case Op::WaitOnAddress:
            std::snprintf(detail, sizeof(detail), "wait passed on address 0x%llx value 0x%llx compare %d reference 0x%llx%s", static_cast<unsigned long long>(entry.address), static_cast<unsigned long long>(entry.b), static_cast<int>(entry.status), static_cast<unsigned long long>(entry.c), (entry.flags & Waited) != 0 ? ", after waiting" : "");
            break;
        case Op::WriteCounter:
            std::snprintf(detail, sizeof(detail), "write counter %llu operation %llu access %llu operand 0x%llx, now 0x%llx", static_cast<unsigned long long>(entry.a), static_cast<unsigned long long>(entry.size & 0xffu), static_cast<unsigned long long>(entry.size >> 8u), static_cast<unsigned long long>(entry.b), static_cast<unsigned long long>(entry.c));
            break;
        case Op::WriteAddress:
        case Op::WriteAddressFromCounter:
        case Op::WriteAddressFromTime:
            std::snprintf(detail, sizeof(detail), "%s 0x%llx value 0x%llx", OpName(entry.op), static_cast<unsigned long long>(entry.address), static_cast<unsigned long long>(entry.b));
            break;
        case Op::MapRun:
            std::snprintf(detail, sizeof(detail), "map run 0x%llx+0x%llx physical 0x%llx protection 0x%llx", static_cast<unsigned long long>(entry.address), static_cast<unsigned long long>(entry.size), static_cast<unsigned long long>(entry.a), static_cast<unsigned long long>(entry.c));
            break;
        case Op::WindowMapDirect:
        case Op::WindowMapZero:
        case Op::WindowReserve:
        case Op::WindowUnmap:
        case Op::WindowProtect: {
            char outcome[48] = "";
            if ((entry.flags & Threw) != 0) std::snprintf(outcome, sizeof(outcome), ", threw");
            else if (entry.status != 0) std::snprintf(outcome, sizeof(outcome), ", failed 0x%x", static_cast<unsigned>(entry.status));
            std::snprintf(detail, sizeof(detail), "%s 0x%llx+0x%llx backing serial %llu -> %llu (0x%llx)%s%s", OpName(entry.op), static_cast<unsigned long long>(entry.address), static_cast<unsigned long long>(entry.size), static_cast<unsigned long long>(entry.a), static_cast<unsigned long long>(entry.b), static_cast<unsigned long long>(entry.c), (entry.flags & InWindow) != 0 ? " in the mapper window" : "", outcome);
            break;
        }
        case Op::Count:
            range("unknown");
            break;
        default:
            std::snprintf(detail, sizeof(detail), "%s 0x%llx+0x%llx source or offset 0x%llx type %lld protection 0x%llx", OpName(entry.op), static_cast<unsigned long long>(entry.address), static_cast<unsigned long long>(entry.size), static_cast<unsigned long long>(entry.a), static_cast<long long>(static_cast<std::int64_t>(entry.b)), static_cast<unsigned long long>(entry.c));
            break;
    }
    char when[40];
    relativeMs(entry.ns, at, when, sizeof(when));
    std::snprintf(out, capacity, "[ampr history] #%llu %s %s%s\n", static_cast<unsigned long long>(entry.sequence), when, detail, where);
}

void printNewest(std::size_t newest, bool failing, const char* reason) {
    auto& state = ring();
    std::unique_lock lock(state.mutex, std::defer_lock);
    if (failing) {
        for (int attempt = 0; attempt < 100 && !lock.try_lock(); ++attempt) std::this_thread::yield();
    } else {
        lock.lock();
    }
    char line[512];
    if (!lock.owns_lock()) {
        const int length = std::snprintf(line, sizeof(line), "[ampr history] %s: the ring is busy\n", reason);
        if (length > 0) writeText(line, static_cast<std::size_t>(length));
        return;
    }
    const auto recorded = state.recorded;
    const auto shown = std::min<std::uint64_t>({recorded, Capacity, newest});
    int length = std::snprintf(line, sizeof(line), "[ampr history] %s: %llu AMPR and direct memory events recorded (APS5_AMPR_HISTORY), the newest %llu, oldest first\n", reason, static_cast<unsigned long long>(recorded), static_cast<unsigned long long>(shown));
    if (length > 0) writeText(line, std::min(static_cast<std::size_t>(length), sizeof(line) - 1));
    const auto at = now();
    for (auto sequence = recorded - shown; sequence < recorded; ++sequence) {
        format(state.entries[sequence % Capacity], at, line, sizeof(line));
        writeText(line, std::strlen(line));
    }
}

void reportFailure() noexcept {
    try {
        printNewest(PrintedAtEnd, true, "failure report");
    } catch (...) {
        static constexpr char text[] = "[ampr history] failure report: printing failed\n";
        writeText(text, sizeof(text) - 1);
    }
}

void reportExit() {
    printNewest(PrintedAtEnd, false, "exit");
}

struct FailureRegistration {
    bool registered = false;
    ~FailureRegistration() {
        if (registered) LibcUnregisterFailureReport_nid_no_patch(reportFailure);
    }
};

FailureRegistration failureRegistration;

}

bool Enabled() {
    static const bool enabled = [] {
        if (std::getenv("APS5_AMPR_HISTORY") == nullptr) return false;
        ring().entries = std::make_unique<Entry[]>(Capacity);
        LibcRegisterFailureReport_nid_no_patch(reportFailure);
        failureRegistration.registered = true;
        try {
            LibcRegisterShutdown_nid_postfix(reportExit);
        } catch (const std::exception&) {
        }
        return true;
    }();
    return enabled;
}

void Note(Entry entry) {
    if (!Enabled()) return;
    entry.ns = now();
    if (entry.id == 0 && t_id != 0) {
        entry.id = t_id;
        if (t_amm) entry.flags |= Amm;
    }
    auto& state = ring();
    std::lock_guard lock(state.mutex);
    entry.sequence = state.recorded;
    state.entries[state.recorded % Capacity] = entry;
    ++state.recorded;
}

Scope::Scope(bool amm, std::uint32_t id) : active(Enabled()), amm(amm), id(id) {
    if (!active) return;
    exceptions = std::uncaught_exceptions();
    previousAmm = std::exchange(t_amm, amm);
    previousId = std::exchange(t_id, id);
}

Scope::~Scope() {
    if (!active) return;
    t_amm = previousAmm;
    t_id = previousId;
    if (amm && std::uncaught_exceptions() > exceptions) RetireCounterWrites(id);
}

bool InAmm() {
    return t_id != 0 && t_amm;
}

void QueueCounterWrites(const std::uint8_t* base, std::uint32_t bytes, std::uint32_t id) {
    if (!Enabled() || base == nullptr) return;
    std::vector<std::uint32_t> counters;
    std::uint32_t cursor = 0;
    while (cursor < bytes) {
        if (bytes - cursor < Apr::NopHeaderBytes) break;
        std::uint32_t first = 0;
        std::memcpy(&first, base + cursor, sizeof(first));
        if (Apr::IsNopHeader(first)) {
            cursor += Apr::NopDwords(first) * Apr::NopHeaderBytes;
            continue;
        }
        if ((first & 0xffu) == 0x28u) {
            cursor += (first & 0xc0000fffu) == 0x528u ? 24u : 20u;
            continue;
        }
        if ((first & 0xffu) == static_cast<std::uint32_t>(Apr::Opcode::CompactReadFileGather)) {
            cursor += sizeof(Apr::CompactReadFileGatherCommand);
            continue;
        }
        if (bytes - cursor < sizeof(Apr::CommandHeader)) break;
        Apr::CommandHeader header;
        std::memcpy(&header, base + cursor, sizeof(header));
        if (header.bytes < sizeof(header) || header.bytes > bytes - cursor) break;
        if (header.opcode == Apr::Opcode::WriteCounter && header.bytes >= sizeof(Apr::WriteCounterCommand)) {
            Apr::WriteCounterCommand command;
            std::memcpy(&command, base + cursor, sizeof(command));
            counters.push_back(command.counter % Counters);
            if (command.access == Apr::CounterAccess::Size8) counters.push_back((command.counter + 1u) % Counters);
        }
        cursor += header.bytes;
    }
    if (counters.empty()) return;
    auto& queued = queuedByBuffer();
    std::lock_guard lock(queued.mutex);
    for (const auto counter : counters) queuedWrites[counter].fetch_add(1, std::memory_order_relaxed);
    auto& listed = queued.counters[id];
    listed.insert(listed.end(), counters.begin(), counters.end());
}

void RanCounterWrite(std::uint32_t counter, std::uint8_t access) {
    if (!Enabled() || !InAmm()) return;
    auto& queued = queuedByBuffer();
    std::lock_guard lock(queued.mutex);
    const auto found = queued.counters.find(t_id);
    if (found == queued.counters.end()) return;
    auto& listed = found->second;
    const auto ran = [&](std::uint32_t index) {
        const auto at = std::find(listed.begin(), listed.end(), index % Counters);
        if (at == listed.end()) return;
        listed.erase(at);
        releaseQueued(index);
    };
    ran(counter);
    if (access == static_cast<std::uint8_t>(Apr::CounterAccess::Size8)) ran(counter + 1u);
    if (listed.empty()) queued.counters.erase(found);
}

void RetireCounterWrites(std::uint32_t id) {
    if (!Enabled()) return;
    auto& queued = queuedByBuffer();
    std::lock_guard lock(queued.mutex);
    const auto found = queued.counters.find(id);
    if (found == queued.counters.end()) return;
    for (const auto counter : found->second) releaseQueued(counter);
    queued.counters.erase(found);
}

bool QueuedCounterWrite(std::uint32_t counter) {
    return Enabled() && queuedWrites[counter % Counters].load(std::memory_order_relaxed) > 0;
}

WindowChange::WindowChange(Op op, const void* const* address, std::size_t bytes, std::uint64_t extra) : active(Enabled()), op(op), address(address), bytes(bytes), extra(extra) {
    if (!active) return;
    requested = address != nullptr ? reinterpret_cast<std::uintptr_t>(*address) : 0;
    previous = serialAt(requested);
}

int WindowChange::Result(int value) {
    returned = true;
    result = value;
    return value;
}

WindowChange::~WindowChange() {
    if (!active) return;
    try {
        const auto final = address != nullptr ? reinterpret_cast<std::uintptr_t>(*address) : requested;
        const auto at = final != 0 ? final : requested;
        Entry entry;
        entry.op = op;
        entry.address = at;
        entry.size = bytes;
        entry.a = previous;
        entry.b = serialAt(at);
        entry.c = extra;
        if (inMapperWindow(at, bytes)) entry.flags |= InWindow;
        if (!returned) entry.flags |= Threw;
        entry.status = result;
        Note(entry);
    } catch (...) {
    }
}

const char* OpName(Op op) {
    switch (op) {
        case Op::Submit: return "submit";
        case Op::Complete: return "complete";
        case Op::ReadFile: return "read file";
        case Op::WaitOnCounter: return "wait on counter";
        case Op::WaitOnAddress: return "wait on address";
        case Op::WaitDeferred: return "wait deferred";
        case Op::WriteCounter: return "write counter";
        case Op::WriteAddress: return "write address";
        case Op::WriteAddressFromCounter: return "write address from counter";
        case Op::WriteAddressFromTime: return "write address from time counter";
        case Op::AmmMap: return "AMM map";
        case Op::AmmMapDirect: return "AMM map direct";
        case Op::AmmUnmap: return "AMM unmap";
        case Op::AmmRemap: return "AMM remap";
        case Op::AmmMultiMap: return "AMM multimap";
        case Op::AmmRemapIntoPrt: return "AMM remap into PRT";
        case Op::AmmMapAsPrt: return "AMM map as PRT";
        case Op::AmmUnmapToPrt: return "AMM unmap to PRT";
        case Op::AmmAllocatePrt: return "AMM allocate PRT pages";
        case Op::AmmProtect: return "AMM protect";
        case Op::MapRun: return "map run";
        case Op::WindowMapDirect: return "direct memory map";
        case Op::WindowMapZero: return "direct memory map zero";
        case Op::WindowReserve: return "direct memory reserve";
        case Op::WindowUnmap: return "direct memory unmap";
        case Op::WindowProtect: return "direct memory protect";
        case Op::Count: break;
    }
    return "unknown";
}

std::vector<Entry> Entries() {
    std::vector<Entry> copied;
    if (!Enabled()) return copied;
    auto& state = ring();
    std::lock_guard lock(state.mutex);
    const auto kept = std::min<std::uint64_t>(state.recorded, Capacity);
    copied.reserve(static_cast<std::size_t>(kept));
    for (auto sequence = state.recorded - kept; sequence < state.recorded; ++sequence) copied.push_back(state.entries[sequence % Capacity]);
    return copied;
}

std::string Line(const Entry& entry, std::int64_t at) {
    char line[512];
    format(entry, at, line, sizeof(line));
    return line;
}

std::string Text(std::uint64_t begin, std::uint64_t end, std::size_t newest) {
    if (!Enabled()) return {};
    std::vector<Entry> chosen;
    std::size_t overlapping = 0;
    std::size_t context = 0;
    std::size_t kept = 0;
    {
        auto& state = ring();
        std::lock_guard lock(state.mutex);
        kept = static_cast<std::size_t>(std::min<std::uint64_t>(state.recorded, Capacity));
        const auto first = state.recorded - kept;
        std::set<std::pair<bool, std::uint32_t>> buffers;
        for (auto sequence = state.recorded; sequence-- > first;) {
            const auto& entry = state.entries[sequence % Capacity];
            if (!addressed(entry) || entry.address >= end || entry.address + std::max<std::uint64_t>(entry.size, 1) <= begin) continue;
            ++overlapping;
            if (chosen.size() >= newest) continue;
            chosen.push_back(entry);
            if (entry.id != 0) buffers.emplace((entry.flags & Amm) != 0, entry.id);
        }
        for (auto sequence = state.recorded; sequence-- > first && context < newest;) {
            const auto& entry = state.entries[sequence % Capacity];
            if (addressed(entry) || entry.id == 0 || !buffers.contains({(entry.flags & Amm) != 0, entry.id})) continue;
            chosen.push_back(entry);
            ++context;
        }
    }
    std::sort(chosen.begin(), chosen.end(), [](const Entry& left, const Entry& right) { return left.sequence < right.sequence; });
    const auto at = now();
    char head[256];
    std::snprintf(head, sizeof(head), "[ampr history] over 0x%llx+0x%llx: %zu of the %zu kept entries overlap it, the newest %zu shown with %zu counter, wait and submission entries of their buffers, oldest first\n", static_cast<unsigned long long>(begin), static_cast<unsigned long long>(end - begin), overlapping, kept, chosen.size() - context, context);
    std::string text = head;
    for (const auto& entry : chosen) text += Line(entry, at);
    return text;
}

std::string Newest(std::size_t newest) {
    if (!Enabled()) return {};
    const auto entries = Entries();
    const auto shown = std::min(entries.size(), newest);
    const auto at = now();
    std::string text;
    for (auto index = entries.size() - shown; index < entries.size(); ++index) text += Line(entries[index], at);
    return text;
}

}

extern "C" bool KernelAmprHistoryEnabled_nid_no_patch() {
    return AmprHistory::Enabled();
}

extern "C" std::string KernelAmprHistoryText_nid_no_patch(std::uint64_t begin, std::uint64_t end, std::size_t newest) {
    return AmprHistory::Text(begin, end, newest);
}

extern "C" std::string KernelAmprHistoryNewest_nid_no_patch(std::size_t newest) {
    return AmprHistory::Newest(newest);
}
