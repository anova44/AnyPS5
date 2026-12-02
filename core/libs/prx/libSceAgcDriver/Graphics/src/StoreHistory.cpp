#include "prx/libSceAgcDriver/Graphics/include/StoreHistory.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Recorder.hpp"
#include "prx/libSceAgcDriver/Graphics/include/WriteWatch.hpp"
#include "prx/libkernel/Apr/include/AmprHistory.hpp"
#include "prx/libc/include/HostThreadSlot.hpp"
#include <algorithm>
#include <atomic>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_map>
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <immintrin.h>
#endif

namespace AgcDriver::Graphics::StoreHistory {

namespace {

constexpr const char* Example = "200000000+10000000,80000000000+1000000";

std::string_view trim(std::string_view text) {
    const auto begin = text.find_first_not_of(" \t");
    return begin == std::string_view::npos ? std::string_view{} : text.substr(begin, text.find_last_not_of(" \t") - begin + 1);
}

std::uint64_t hexNumber(const std::string& value, std::string_view text) {
    const std::string entry(trim(text));
    char* parsedEnd = nullptr;
    errno = 0;
    const auto number = std::strtoull(entry.c_str(), &parsedEnd, 16);
    if (entry.empty() || entry.find_first_not_of("0123456789abcdefABCDEFxX") != std::string::npos || parsedEnd != entry.c_str() + entry.size() || errno == ERANGE) {
        throw std::runtime_error("APS5_STORE_HISTORY=\"" + value + "\": \"" + entry + "\" is not a hex number; the value is a comma-separated list of <hex begin>+<hex size> ranges, such as " + Example);
    }
    return number;
}

const Ranges& parsed() {
    static const Ranges ranges = [] {
        Ranges result;
        const char* value = std::getenv("APS5_STORE_HISTORY");
        const std::string_view text = value != nullptr ? trim(value) : std::string_view{};
        if (text.empty()) return result;
        const std::string whole(value);
        for (std::size_t begin = 0; begin <= text.size();) {
            const auto end = std::min(text.find(',', begin), text.size());
            const auto entry = trim(text.substr(begin, end - begin));
            const auto plus = entry.find('+');
            if (plus == std::string_view::npos || entry.find('+', plus + 1) != std::string_view::npos) {
                throw std::runtime_error("APS5_STORE_HISTORY=\"" + whole + "\": \"" + std::string(entry) + "\" is not <hex begin>+<hex size>; the value is a comma-separated list of such ranges, such as " + Example);
            }
            const auto first = hexNumber(whole, entry.substr(0, plus));
            const auto size = hexNumber(whole, entry.substr(plus + 1));
            if (size == 0 || size > std::numeric_limits<std::uint64_t>::max() - first) {
                throw std::runtime_error("APS5_STORE_HISTORY=\"" + whole + "\": the range \"" + std::string(entry) + "\" is empty or ends past the address space");
            }
            result.emplace_back(first, first + size);
            begin = end + 1;
        }
        if (result.size() > MaxRanges) throw std::runtime_error("APS5_STORE_HISTORY=\"" + whole + "\": more than " + std::to_string(MaxRanges) + " ranges");
        return result;
    }();
    return ranges;
}

template <std::size_t Words, std::size_t Alignment>
struct alignas(Alignment) Slot {
    std::array<std::atomic<std::uint64_t>, Words + 1> words;
};

using StorePayload = std::array<std::uint64_t, 9>;
using WaitPayload = std::array<std::uint64_t, 7>;
using StoreSlot = Slot<9, 16>;
using WaitSlot = Slot<7, 64>;

StoreSlot* storeSlots() {
    static StoreSlot* const slots = new StoreSlot[StoreSlots]();
    return slots;
}

StoreSlot* reachSlots() {
    static StoreSlot* const slots = new StoreSlot[ReachSlots]();
    return slots;
}

WaitSlot* waitSlots() {
    static WaitSlot* const slots = new WaitSlot[WaitSlots]();
    return slots;
}

std::atomic<std::uint64_t> storeTickets{0};
std::atomic<std::uint64_t> reachTickets{0};
std::atomic<std::uint64_t> waitTickets{0};

template <std::size_t Words, std::size_t Alignment>
void publish(Slot<Words, Alignment>& slot, std::uint64_t ticket, const std::array<std::uint64_t, Words>& payload) {
    slot.words[0].store(0, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    for (std::size_t index = 0; index < payload.size(); ++index) slot.words[index + 1].store(payload[index], std::memory_order_relaxed);
    slot.words[0].store(ticket + 1, std::memory_order_release);
}

template <std::size_t Words, std::size_t Alignment>
bool read(const Slot<Words, Alignment>& slot, std::uint64_t ticket, std::array<std::uint64_t, Words>& payload) {
    const auto sequence = slot.words[0].load(std::memory_order_acquire);
    if (sequence != ticket + 1) return false;
    for (std::size_t index = 0; index < payload.size(); ++index) payload[index] = slot.words[index + 1].load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    return slot.words[0].load(std::memory_order_relaxed) == sequence;
}

Store decodeStore(std::uint64_t ticket, const StorePayload& payload) {
    Store store;
    store.ticket = ticket;
    store.ns = static_cast<std::int64_t>(payload[0]);
    store.begin = payload[1];
    store.end = payload[2];
    store.program = payload[3];
    store.batch = payload[4];
    store.submission = payload[5];
    store.queue = static_cast<std::uint32_t>(payload[6] & 0xffffu);
    store.path = static_cast<Path>((payload[6] >> 16u) & 0xffu);
    store.flags = static_cast<std::uint8_t>((payload[6] >> 24u) & 0xffu);
    store.aux = static_cast<std::uint32_t>(payload[6] >> 32u);
    store.submitted = payload[7];
    store.completed = payload[8];
    return store;
}

Wait decodeWait(std::uint64_t ticket, const WaitPayload& payload) {
    Wait wait;
    wait.ticket = ticket;
    wait.ns = static_cast<std::int64_t>(payload[0]);
    wait.address = payload[1];
    wait.reference = payload[2];
    wait.value = payload[3];
    wait.batch = payload[4];
    wait.stamp = payload[5];
    wait.queue = static_cast<std::uint32_t>(payload[6] & 0xffffu);
    wait.writer = static_cast<std::uint32_t>((payload[6] >> 16u) & 0xffffu);
    wait.kind = static_cast<WaitKind>((payload[6] >> 32u) & 0xffu);
    wait.flags = static_cast<std::uint8_t>((payload[6] >> 40u) & 0xffu);
    wait.bytes = static_cast<std::uint32_t>(payload[6] >> 48u);
    return wait;
}

std::uint64_t currentQueue() {
    const auto packet = GuestMemory::CurrentPacket();
    return packet.opcode == GuestMemory::NoPacket ? 0xffffu : (packet.queue & 0xffffu);
}

struct SubmissionTag {};
using SubmissionSlot = HostThreadSlot<std::uint64_t, SubmissionTag>;

bool notable(WaitKind kind) {
    return kind == WaitKind::StoreOrdered || kind == WaitKind::LateTrusted || kind == WaitKind::HeldAtSubmit || kind == WaitKind::Timeout;
}

std::pair<std::uint64_t, std::uint64_t> serials() {
    const auto* recorder = Recorder::Active();
    if (recorder == nullptr) return {UnknownSerial, UnknownSerial};
    return {recorder->SubmittedSerial(), recorder->FinishedSerial()};
}

std::string serialText(std::uint64_t serial) {
    return serial == UnknownSerial ? std::string("?") : std::to_string(serial);
}

std::string hexText(std::uint64_t value) {
    char text[24];
    std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(value));
    return text;
}

std::string relative(std::int64_t ns, std::int64_t now) {
    char text[40];
    std::snprintf(text, sizeof(text), "%+.3f ms", static_cast<double>(ns - now) / 1e6);
    return text;
}

std::string queueText(std::uint32_t queue) {
    return queue == 0xffffu ? std::string("-") : hexText(queue);
}

std::string line(const std::string& text) {
    return "[store history] " + text + "\n";
}

std::string summaryLine(const std::string& text) {
    return "[store summary] " + text + "\n";
}

std::string rangesText() {
    std::string ranges;
    for (const auto& [first, last] : parsed()) ranges += (ranges.empty() ? "" : ",") + hexText(first) + "+" + hexText(last - first);
    return ranges;
}

void relax() {
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
    _mm_pause();
#else
    std::this_thread::yield();
#endif
}

void acquire(std::uint32_t& word) {
    std::atomic_ref<std::uint32_t> lock(word);
    unsigned spins = 0;
    while (lock.exchange(1, std::memory_order_acquire) != 0) {
        while (lock.load(std::memory_order_relaxed) != 0) {
            if (spins < SummarySpins) {
                ++spins;
                relax();
            } else {
                std::this_thread::yield();
            }
        }
    }
}

void release(std::uint32_t& word) {
    std::atomic_ref<std::uint32_t>(word).store(0, std::memory_order_release);
}

class Held {
public:
    explicit Held(std::uint32_t& word) : word(word) { acquire(word); }
    ~Held() { release(word); }
    Held(const Held&) = delete;
    Held& operator=(const Held&) = delete;

private:
    std::uint32_t& word;
};

std::uint64_t mix(std::uint64_t value) {
    value ^= value >> 33u;
    value *= 0xff51afd7ed558ccdull;
    value ^= value >> 33u;
    value *= 0xc4ceb9fe1a85ec53ull;
    value ^= value >> 33u;
    return value;
}

std::uint64_t kindOf(Path path, std::uint8_t flags, std::uint32_t aux) {
    return std::uint64_t{static_cast<std::uint8_t>(path)} | (std::uint64_t{flags} << 8u) | (std::uint64_t{aux} << 32u);
}

std::string plural(std::uint64_t count, const char* noun) {
    return std::to_string(count) + " " + noun + (count == 1 ? "" : "s");
}

std::string batchText(std::uint64_t batch, std::uint64_t trip) {
    if (batch == 0) return "batch -";
    char text[64];
    std::snprintf(text, sizeof(text), "batch %llu (trip%+lld)", static_cast<unsigned long long>(batch), static_cast<long long>(batch) - static_cast<long long>(trip));
    return text;
}

std::string momentText(const Moment& moment, std::uint64_t trip, std::int64_t now) {
    std::string text = relative(moment.ns, now) + " " + batchText(moment.batch, trip) + " queue " + queueText(moment.queue) + " submission " + (moment.submission != 0 ? std::to_string(moment.submission) : std::string("-"));
    if (moment.submitted == UnknownSerial && moment.completed == UnknownSerial) return text + ", no recorder";
    return text + ", batches through " + serialText(moment.submitted) + " submitted and " + serialText(moment.completed) + " completed";
}

bool older(const Summary& a, const Summary& b) {
    return std::tie(a.last.ns, a.first.ns, a.begin, a.end, a.program, a.path, a.flags, a.aux) < std::tie(b.last.ns, b.first.ns, b.begin, b.end, b.program, b.path, b.flags, b.aux);
}

class Newest {
public:
    explicit Newest(std::size_t limit) : limit(limit) {}

    void Add(const Summary& summary) {
        ++records;
        stores += summary.count;
        if (kept.size() < limit) {
            kept.push_back(summary);
            std::push_heap(kept.begin(), kept.end(), oldestOnTop);
            return;
        }
        if (limit == 0 || !older(kept.front(), summary)) {
            drop(summary);
            return;
        }
        std::pop_heap(kept.begin(), kept.end(), oldestOnTop);
        drop(kept.back());
        kept.back() = summary;
        std::push_heap(kept.begin(), kept.end(), oldestOnTop);
    }

    std::size_t Size() const { return kept.size(); }

    std::vector<Summary> Sorted() const {
        auto sorted = kept;
        std::sort(sorted.begin(), sorted.end(), older);
        return sorted;
    }

    std::uint64_t records = 0;
    std::uint64_t stores = 0;
    std::uint64_t droppedRecords = 0;
    std::uint64_t droppedStores = 0;
    bool dropped = false;
    Summary newestDropped;

private:
    static bool oldestOnTop(const Summary& a, const Summary& b) { return older(b, a); }

    void drop(const Summary& summary) {
        ++droppedRecords;
        droppedStores += summary.count;
        if (!dropped || older(newestDropped, summary)) newestDropped = summary;
        dropped = true;
    }

    std::size_t limit;
    std::vector<Summary> kept;
};

struct Writer {
    std::uint64_t records = 0;
    std::uint64_t stores = 0;
    Moment first;
    Moment last;
};

struct ElementScan {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    std::size_t sameAs = std::numeric_limits<std::size_t>::max();
    bool covered = false;
    Newest inside{TripSummaryRecords};
    Newest outside{TripSummaryRecords};
    std::unordered_map<std::uint64_t, Writer> writers;
};

std::string extentText(const Summary& summary, std::uint64_t begin, std::uint64_t end) {
    const auto before = summary.begin < begin ? begin - summary.begin : 0;
    const auto after = summary.end > end ? summary.end - end : 0;
    return ", extends " + hexText(before) + " before and " + hexText(after) + " after the element";
}

std::string printNewest(const Newest& newest, const char* what, std::uint64_t program, std::uint64_t batch, std::int64_t now, std::size_t& budget, std::size_t share, const std::uint64_t* element) {
    const auto sorted = newest.Sorted();
    const auto take = std::min(sorted.size(), budget);
    budget -= take;
    const auto skipped = sorted.size() - take;
    std::string text = summaryLine(std::string("  ") + what + ": " + plural(newest.records, "record") + " of " + plural(newest.stores, "store") + ", the newest " + std::to_string(take) + " by last store, oldest first");
    const auto notRecords = newest.droppedRecords + skipped;
    if (notRecords != 0) {
        std::uint64_t notStores = newest.droppedStores;
        for (std::size_t index = 0; index < skipped; ++index) notStores += sorted[index].count;
        const auto& newestNot = skipped != 0 ? sorted[skipped - 1] : newest.newestDropped;
        text.pop_back();
        text += "; not printed: " + plural(notRecords, "record") + " of " + plural(notStores, "store") + ", the newest of them last stored " + relative(newestNot.last.ns, now) + " " + batchText(newestNot.last.batch, batch);
        if (skipped != 0) text += ", this element's share of the trip's " + std::to_string(TripSummaryLines) + " record lines is " + std::to_string(share);
        text += "\n";
    }
    for (auto index = skipped; index < sorted.size(); ++index) {
        auto entry = SummaryLine(sorted[index], program, batch, now);
        if (element != nullptr) entry += extentText(sorted[index], element[0], element[1]);
        text += summaryLine("    " + entry);
    }
    return text;
}

}

struct SummaryTable::State {
    struct alignas(64) Head {
        std::uint32_t lock = 0;
        std::array<std::uint16_t, SummaryWays> tags{};
        std::array<std::uint32_t, SummaryWays> slots{};
    };

    struct Record {
        std::uint64_t begin = 0;
        std::uint64_t end = 0;
        std::uint64_t program = 0;
        std::uint64_t kind = 0;
        std::uint64_t count = 0;
        std::uint64_t queues = 0;
        std::array<std::uint64_t, 5> first{};
        std::array<std::uint64_t, 5> last{};
    };

    static constexpr std::size_t ChunkShift = 16;

    explicit State(std::size_t sets)
        : mask(sets - 1),
          capacity(sets * SummaryWays),
          shift(std::min<std::size_t>(ChunkShift, static_cast<std::size_t>(std::countr_zero(sets * SummaryWays)))),
          heads(new Head[sets]()),
          chunks(new std::atomic<Record*>[std::max<std::size_t>(1, (sets * SummaryWays) >> shift)]()),
          chunkCount(std::max<std::size_t>(1, (sets * SummaryWays) >> shift)) {
        if (sets == 0 || (sets & (sets - 1)) != 0 || capacity > std::numeric_limits<std::uint32_t>::max()) throw std::invalid_argument("store summary: the set count must be a power of two below 2^29");
    }

    ~State() {
        for (std::size_t index = 0; index < chunkCount; ++index) delete[] chunks[index].load(std::memory_order_relaxed);
    }

    Record& record(std::uint32_t index) {
        const auto chunk = index >> shift;
        auto* records = chunks[chunk].load(std::memory_order_acquire);
        if (records == nullptr) {
            std::lock_guard guard(chunkMutex);
            records = chunks[chunk].load(std::memory_order_relaxed);
            if (records == nullptr) {
                records = new Record[std::size_t{1} << shift]();
                chunks[chunk].store(records, std::memory_order_release);
            }
        }
        return records[index & ((std::uint32_t{1} << shift) - 1u)];
    }

    static std::array<std::uint64_t, 5> moment(const Store& store) {
        return {static_cast<std::uint64_t>(store.ns), store.batch, store.submission, store.submitted, store.completed};
    }

    static Moment decode(const std::array<std::uint64_t, 5>& words, std::uint32_t queue) {
        return {static_cast<std::int64_t>(words[0]), words[1], words[2], words[3], words[4], queue};
    }

    std::size_t mask;
    std::size_t capacity;
    std::size_t shift;
    std::unique_ptr<Head[]> heads;
    std::unique_ptr<std::atomic<Record*>[]> chunks;
    std::size_t chunkCount;
    std::mutex chunkMutex;
    std::atomic<std::uint32_t> next{0};
    std::atomic<std::uint64_t> evicted{0};
    std::atomic<std::uint64_t> evictedStores{0};
    std::atomic<std::int64_t> newestEvicted{std::numeric_limits<std::int64_t>::min()};
};

SummaryTable::SummaryTable(std::size_t sets) : state(std::make_unique<State>(sets)) {}

SummaryTable::~SummaryTable() = default;

void SummaryTable::Add(const Store& store) {
    auto& table = *state;
    const auto kind = kindOf(store.path, store.flags, store.aux);
    const auto hash = mix(store.begin ^ mix(store.end ^ mix(store.program ^ mix(kind))));
    auto& head = table.heads[hash & table.mask];
    const auto tag = static_cast<std::uint16_t>((hash >> 48u) | 1u);
    const auto queue = std::uint64_t{store.queue & 0xffffu};
    const Held held(head.lock);
    std::size_t empty = SummaryWays;
    for (std::size_t way = 0; way < SummaryWays; ++way) {
        if (head.tags[way] == 0) {
            if (empty == SummaryWays) empty = way;
            continue;
        }
        if (head.tags[way] != tag) continue;
        auto& record = table.record(head.slots[way]);
        if (record.begin != store.begin || record.end != store.end || record.program != store.program || record.kind != kind) continue;
        ++record.count;
        if (store.ns >= static_cast<std::int64_t>(record.last[0])) {
            record.last = State::moment(store);
            record.queues = (record.queues & 0xffffu) | (queue << 16u);
        }
        if (store.ns < static_cast<std::int64_t>(record.first[0])) {
            record.first = State::moment(store);
            record.queues = (record.queues & ~std::uint64_t{0xffffu}) | queue;
        }
        return;
    }
    State::Record* record = nullptr;
    if (empty != SummaryWays) {
        const auto index = table.next.fetch_add(1, std::memory_order_relaxed);
        record = &table.record(index);
        head.slots[empty] = index;
        head.tags[empty] = tag;
    } else {
        std::size_t victim = 0;
        for (std::size_t way = 1; way < SummaryWays; ++way) {
            if (table.record(head.slots[way]).last[0] < table.record(head.slots[victim]).last[0]) victim = way;
        }
        head.tags[victim] = tag;
        record = &table.record(head.slots[victim]);
        table.evicted.fetch_add(1, std::memory_order_relaxed);
        table.evictedStores.fetch_add(record->count, std::memory_order_relaxed);
        const auto ns = static_cast<std::int64_t>(record->last[0]);
        auto seen = table.newestEvicted.load(std::memory_order_relaxed);
        while (seen < ns && !table.newestEvicted.compare_exchange_weak(seen, ns, std::memory_order_relaxed)) {}
    }
    record->begin = store.begin;
    record->end = store.end;
    record->program = store.program;
    record->kind = kind;
    record->count = 1;
    record->queues = queue | (queue << 16u);
    record->first = State::moment(store);
    record->last = record->first;
}

void SummaryTable::Visit(const std::function<void(const Summary&)>& visit) const {
    auto& table = *state;
    std::array<Summary, SummaryWays> copied{};
    for (std::size_t set = 0; set <= table.mask; ++set) {
        auto& head = table.heads[set];
        std::size_t count = 0;
        {
            const Held held(head.lock);
            for (std::size_t way = 0; way < SummaryWays; ++way) {
                if (head.tags[way] == 0) continue;
                const auto& record = table.record(head.slots[way]);
                auto& summary = copied[count++];
                summary.begin = record.begin;
                summary.end = record.end;
                summary.program = record.program;
                summary.path = static_cast<Path>(record.kind & 0xffu);
                summary.flags = static_cast<std::uint8_t>((record.kind >> 8u) & 0xffu);
                summary.aux = static_cast<std::uint32_t>(record.kind >> 32u);
                summary.count = record.count;
                summary.first = State::decode(record.first, static_cast<std::uint32_t>(record.queues & 0xffffu));
                summary.last = State::decode(record.last, static_cast<std::uint32_t>((record.queues >> 16u) & 0xffffu));
            }
        }
        for (std::size_t index = 0; index < count; ++index) visit(copied[index]);
    }
}

std::size_t SummaryTable::Capacity() const {
    return state->capacity;
}

std::uint64_t SummaryTable::Kept() const {
    return state->next.load(std::memory_order_acquire);
}

std::uint64_t SummaryTable::Evicted() const {
    return state->evicted.load(std::memory_order_acquire);
}

std::uint64_t SummaryTable::EvictedStores() const {
    return state->evictedStores.load(std::memory_order_acquire);
}

std::int64_t SummaryTable::NewestEvicted() const {
    return Evicted() == 0 ? 0 : state->newestEvicted.load(std::memory_order_acquire);
}

bool SummaryEnabled() {
    static const bool enabled = [] {
        if (std::getenv("APS5_STORE_HISTORY_SUMMARY") == nullptr) return false;
        if (!Enabled()) throw std::runtime_error("APS5_STORE_HISTORY_SUMMARY is set without APS5_STORE_HISTORY: the summary coalesces the stores over that switch's ranges, such as " + std::string(Example));
        return true;
    }();
    return enabled;
}

SummaryTable& Summaries() {
    static SummaryTable* const table = new SummaryTable(SummarySets);
    return *table;
}

SummaryTable& ReachSummaries() {
    static SummaryTable* const table = new SummaryTable(ReachSummarySets);
    return *table;
}

std::string SummaryLine(const Summary& summary, std::uint64_t program, std::uint64_t batch, std::int64_t now) {
    std::string text = (summary.program == program ? "tripping program " : "other writer ") + hexText(summary.program) + ": " + PathName(summary.path);
    text += (summary.flags & Cpu) != 0 ? " by the CPU" : " on the GPU";
    if ((summary.flags & Reach) != 0) text += ", reach";
    if ((summary.flags & Whole) != 0) text += ", whole";
    if ((summary.flags & Changed) != 0) text += ", changed bytes";
    if ((summary.flags & Completion) != 0) text += ", in a batch completion";
    text += " " + hexText(summary.begin) + "+" + hexText(summary.end - summary.begin);
    if (summary.path == Path::GpuWriteNote && summary.aux != 0) text += " element " + std::to_string(summary.aux - 1);
    if (summary.path == Path::LabelStore || (summary.path == Path::PacketStore && summary.aux != 0)) text += std::string(" route ") + LabelRouteName(summary.aux);
    text += ": " + plural(summary.count, "store") + ", first " + momentText(summary.first, batch, now) + "; last " + momentText(summary.last, batch, now);
    return text;
}

std::string SummaryText(const SummaryTable& table, const SummaryTable& reach, std::span<const std::pair<std::uint64_t, std::uint64_t>> elements, std::uint64_t program, std::uint64_t batch, std::int64_t now) {
    std::string text;
    if (!Enabled()) return text;
    const auto shown = std::min(elements.size(), TripElements);
    std::vector<ElementScan> scans(shown);
    for (std::size_t index = 0; index < shown; ++index) {
        auto& scan = scans[index];
        scan.begin = elements[index].first;
        scan.end = elements[index].second;
        scan.covered = Intersects(scan.begin, scan.end);
        for (std::size_t earlier = 0; earlier < index; ++earlier) {
            if (scans[earlier].begin == scan.begin && scans[earlier].end == scan.end) {
                scan.sameAs = earlier;
                break;
            }
        }
    }
    std::uint64_t kept = 0;
    table.Visit([&](const Summary& summary) {
        kept += summary.count;
        for (auto& scan : scans) {
            if (!scan.covered || scan.sameAs != std::numeric_limits<std::size_t>::max() || summary.end <= scan.begin || scan.end <= summary.begin) continue;
            if (scan.begin <= summary.begin && summary.end <= scan.end) scan.inside.Add(summary);
            else scan.outside.Add(summary);
            auto& writer = scan.writers[summary.program];
            if (writer.records == 0 || summary.first.ns < writer.first.ns) writer.first = summary.first;
            if (writer.records == 0 || summary.last.ns > writer.last.ns) writer.last = summary.last;
            ++writer.records;
            writer.stores += summary.count;
        }
    });
    std::uint64_t reachKept = 0;
    Newest reached(TripSummaryReach);
    reach.Visit([&](const Summary& summary) {
        reachKept += summary.count;
        for (const auto& scan : scans) {
            if (!scan.covered || summary.end <= scan.begin || scan.end <= summary.begin) continue;
            reached.Add(summary);
            break;
        }
    });
    const auto evictedText = [now](const SummaryTable& from) {
        const auto sets = from.Capacity() / SummaryWays;
        const auto bound = "at most " + std::to_string(from.Capacity()) + " in " + plural(sets, "set") + " of " + std::to_string(SummaryWays) + ", ";
        if (from.Evicted() == 0) return bound + "none evicted";
        return bound + plural(from.Evicted(), "record") + " of " + plural(from.EvictedStores(), "store") + " evicted, the newest of them last stored " + relative(from.NewestEvicted(), now);
    };
    text += summaryLine("loop guard trip of program " + hexText(program) + " batch " + std::to_string(batch) + ": " + plural(kept + table.EvictedStores(), "store") + " AnyPS5 made over " + rangesText() + " coalesced into " + plural(table.Kept(), "record") + " (" + evictedText(table) + ") and " + std::to_string(reachKept + reach.EvictedStores()) + " address-store reach entries" + " into " + plural(reach.Kept(), "record") + " (" + evictedText(reach) + "); per element, every record whose range intersects it");
    std::vector<std::size_t> shares(shown, 0);
    std::vector<std::size_t> order;
    for (std::size_t index = 0; index < shown; ++index) {
        if (scans[index].covered && scans[index].sameAs == std::numeric_limits<std::size_t>::max()) order.push_back(index);
    }
    const auto need = [&scans](std::size_t index) { return scans[index].inside.Size() + scans[index].outside.Size(); };
    std::stable_sort(order.begin(), order.end(), [&need](std::size_t a, std::size_t b) { return need(a) < need(b); });
    std::size_t lines = TripSummaryLines;
    for (std::size_t at = 0; at < order.size(); ++at) {
        shares[order[at]] = std::min(need(order[at]), lines / (order.size() - at));
        lines -= shares[order[at]];
    }
    for (std::size_t index = 0; index < shown; ++index) {
        const auto& scan = scans[index];
        const auto head = "element " + std::to_string(index) + " " + hexText(scan.begin) + "+" + hexText(scan.end - scan.begin) + ": ";
        if (!scan.covered) {
            text += summaryLine(head + "outside the APS5_STORE_HISTORY ranges");
            continue;
        }
        if (scan.sameAs != std::numeric_limits<std::size_t>::max()) {
            text += summaryLine(head + "the range of element " + std::to_string(scan.sameAs) + ", as above");
            continue;
        }
        std::vector<std::pair<std::uint64_t, Writer>> others;
        const Writer* tripping = nullptr;
        for (const auto& [writer, totals] : scan.writers) {
            if (writer == program) tripping = &totals;
            else others.emplace_back(writer, totals);
        }
        std::sort(others.begin(), others.end(), [](const auto& a, const auto& b) { return std::tie(a.second.last.ns, a.first) < std::tie(b.second.last.ns, b.first); });
        const auto otherShown = std::min(others.size(), TripSummaryWriters);
        text += summaryLine(head + plural(scan.inside.records + scan.outside.records, "record") + " of " + plural(scan.inside.stores + scan.outside.stores, "store") + " intersect it, " + std::to_string(scan.inside.records) + " inside it and " + std::to_string(scan.outside.records) + " extending outside it, by " + plural(scan.writers.size(), "writer") + ", " + std::to_string(others.size()) + " of them other than the tripping program " + hexText(program) + " (the newest " + std::to_string(otherShown) + " by last store, oldest first)");
        const auto writerText = [&](const char* role, std::uint64_t writer, const Writer& totals) {
            return summaryLine(std::string("  ") + role + " " + hexText(writer) + ": " + plural(totals.records, "record") + ", " + plural(totals.stores, "store") + ", first " + relative(totals.first.ns, now) + " " + batchText(totals.first.batch, batch) + ", last " + relative(totals.last.ns, now) + " " + batchText(totals.last.batch, batch));
        };
        for (auto at = others.size() - otherShown; at < others.size(); ++at) text += writerText("other writer", others[at].first, others[at].second);
        if (tripping != nullptr) text += writerText("tripping program", program, *tripping);
        const std::array<std::uint64_t, 2> range{scan.begin, scan.end};
        std::size_t budget = shares[index];
        text += printNewest(scan.inside, "inside the element", program, batch, now, budget, shares[index], nullptr);
        text += printNewest(scan.outside, "extending outside the element", program, batch, now, budget, shares[index], range.data());
    }
    if (elements.size() > shown) text += summaryLine(std::to_string(elements.size() - shown) + " more elements not shown");
    std::size_t reachBudget = TripSummaryReach;
    text += printNewest(reached, "address-store reach records intersecting the elements", program, batch, now, reachBudget, TripSummaryReach, nullptr);
    return text;
}

void CheckSettings() {
    static_cast<void>(parsed());
    static_cast<void>(SummaryEnabled());
}

bool Enabled() {
    static const bool enabled = !parsed().empty();
    return enabled;
}

const Ranges& Configured() {
    return parsed();
}

bool Intersects(std::uint64_t begin, std::uint64_t end) {
    if (!Enabled() || end <= begin) return false;
    for (const auto& [first, last] : parsed()) {
        if (begin < last && first < end) return true;
    }
    return false;
}

std::int64_t Now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void SetSubmission(std::uint64_t serial) {
    SubmissionSlot::Set(serial);
}

std::uint64_t Submission() {
    return Enabled() ? SubmissionSlot::Get() : 0;
}

void Note(Path path, std::uint8_t flags, std::uint64_t begin, std::uint64_t end, std::uint64_t program, std::uint64_t batch, std::uint32_t aux) {
    if (path == Path::None || !Intersects(begin, end)) return;
    const bool completion = Recorder::InCompletion();
    if (completion) flags |= Completion;
    const auto [submitted, completed] = serials();
    const auto queue = completion ? std::uint64_t{0xffffu} : currentQueue();
    const auto submission = completion ? 0 : SubmissionSlot::Get();
    const auto ns = Now();
    const auto packed = queue | (std::uint64_t{static_cast<std::uint8_t>(path)} << 16u) | (std::uint64_t{flags} << 24u) | (std::uint64_t{aux} << 32u);
    const StorePayload payload{static_cast<std::uint64_t>(ns), begin, end, program, batch, submission, packed, submitted, completed};
    if (SummaryEnabled()) ((flags & Reach) != 0 ? ReachSummaries() : Summaries()).Add({0, ns, begin, end, program, batch, submission, submitted, completed, static_cast<std::uint32_t>(queue), path, flags, aux});
    if ((flags & Reach) != 0) {
        const auto ticket = reachTickets.fetch_add(1, std::memory_order_relaxed);
        publish(reachSlots()[ticket % ReachSlots], ticket, payload);
        return;
    }
    const auto ticket = storeTickets.fetch_add(1, std::memory_order_relaxed);
    publish(storeSlots()[ticket % StoreSlots], ticket, payload);
}

void NoteWait(WaitKind kind, std::uint32_t queue, std::uint32_t writer, std::uint64_t address, std::size_t bytes, std::uint64_t reference, std::uint64_t value, std::uint64_t stamp, std::uint8_t flags) {
    if (!Enabled()) return;
    auto* slots = waitSlots();
    const auto packed = std::uint64_t{queue & 0xffffu} | (std::uint64_t{writer & 0xffffu} << 16u) | (std::uint64_t{static_cast<std::uint8_t>(kind)} << 32u) | (std::uint64_t{flags} << 40u) | (std::uint64_t{std::min<std::size_t>(bytes, 0xffffu)} << 48u);
    const WaitPayload payload{static_cast<std::uint64_t>(Now()), address, reference, value, WriteWatch::RecorderBatch(), stamp, packed};
    const auto ticket = waitTickets.fetch_add(1, std::memory_order_relaxed);
    publish(slots[ticket % WaitSlots], ticket, payload);
}

void NoteLabel(int route, std::uint32_t queue, std::uint64_t address, std::span<const std::byte> bytes, std::uint64_t batch, std::uint64_t stamp) {
    if (!Enabled()) return;
    std::uint64_t value = 0;
    std::memcpy(&value, bytes.data(), std::min(bytes.size(), sizeof(value)));
    auto* slots = waitSlots();
    const auto packed = std::uint64_t{queue & 0xffffu} | (std::uint64_t{static_cast<std::uint32_t>(route) & 0xffffu} << 16u) | (std::uint64_t{static_cast<std::uint8_t>(WaitKind::Label)} << 32u) | (std::uint64_t{std::min<std::size_t>(bytes.size(), 0xffffu)} << 48u);
    const WaitPayload payload{static_cast<std::uint64_t>(Now()), address, 0, value, batch, stamp, packed};
    const auto ticket = waitTickets.fetch_add(1, std::memory_order_relaxed);
    publish(slots[ticket % WaitSlots], ticket, payload);
}

const char* PathName(Path path) {
    switch (path) {
        case Path::None: return "none";
        case Path::GpuWriteNote: return "GPU write note";
        case Path::GpuWriteOutside: return "GPU write note, written range outside the elements";
        case Path::GpuAddressStores: return "GPU address stores, pages the shader stored to";
        case Path::StagedCopyBackChanged: return "staged copy-back, changed bytes";
        case Path::StagedCopyBackWhole: return "staged copy-back, whole range";
        case Path::CarriedShadowTake: return "carried-shadow take";
        case Path::CarriedShadowPublish: return "carried-shadow publish";
        case Path::CpuWriteBackHeapMirror: return "CPU write-back, heap mirror";
        case Path::CpuWriteBackImageMirror: return "CPU write-back, image mirror";
        case Path::CpuWriteBackCopy: return "CPU write-back, CPU copy";
        case Path::CpuWriteBackSparseCopy: return "CPU write-back, sparse CPU copy";
        case Path::CpuWriteBackStaging: return "CPU write-back, staging without a copy-back";
        case Path::LabelStore: return "label store";
        case Path::LabelCompletionStore: return "label completion store";
        case Path::GuestLabelStore: return "guest label store";
        case Path::PacketStore: return "packet store";
        case Path::PacketOnCpu: return "packet executed on the CPU";
        case Path::DmaCopy: return "DMA_DATA copy";
        case Path::CopyHle: return "copy HLE";
        case Path::BufferFill: return "buffer fill";
        case Path::RecordStore: return "recorded store";
        case Path::UnitShadowPublish: return "unit shadow publish";
        case Path::ImageStoreBack: return "image store-back";
        case Path::ColorStoreBack: return "color target store-back";
        case Path::ColorPublication: return "native multisample color publication";
        case Path::DepthPublication: return "native multisample depth publication";
        case Path::DccKeyStore: return "DCC key store";
        case Path::HtileFill: return "HTILE word fill";
        case Path::HtileClear: return "HTILE depth clear";
        case Path::HtileExpansion: return "HTILE expansion";
        case Path::CmaskClear: return "CMASK clear";
        case Path::CmaskExpansion: return "CMASK expansion";
        case Path::ColorClear: return "color clear texels";
        case Path::OcclusionDump: return "occlusion counter dump";
        case Path::Count: break;
    }
    return "unknown path";
}

const char* WaitKindName(WaitKind kind) {
    switch (kind) {
        case WaitKind::Satisfied: return "satisfied at entry";
        case WaitKind::Polled: return "satisfied after polling";
        case WaitKind::StoreOrdered: return "ordered by a store";
        case WaitKind::LabelTable: return "label-table pass";
        case WaitKind::LateTrusted: return "late-trusted pass";
        case WaitKind::PipelineLabel: return "draw pipeline label pass";
        case WaitKind::HeldAtSubmit: return "held at submit";
        case WaitKind::Timeout: return "timeout";
        case WaitKind::Settled: return "settled";
        case WaitKind::Label: return "label";
        case WaitKind::Count: break;
    }
    return "unknown";
}

const char* LabelRouteName(std::uint32_t route) {
    switch (route) {
        case 0: return "on the GPU";
        case 1: return "by the CPU at once";
        case 2: return "by the CPU after a drain, behind a listed copied writer";
        case 3: return "by the CPU, no host import";
        case 4: return "by the CPU, not storable on the GPU";
        case 5: return "by the CPU at the reap of its batch, behind its completions";
        case 7: return "by the CPU after a sync, no host import";
        default: return "by the CPU";
    }
}

std::uint64_t StoresRecorded() {
    return storeTickets.load(std::memory_order_acquire);
}

std::uint64_t ReachRecorded() {
    return reachTickets.load(std::memory_order_acquire);
}

std::uint64_t WaitsRecorded() {
    return waitTickets.load(std::memory_order_acquire);
}

std::vector<Found> Collect(std::span<const Query> queries) {
    std::vector<Found> found(queries.size());
    if (!Enabled() || queries.empty()) return found;
    const auto scan = [&](const StoreSlot* slots, std::size_t capacity, const std::atomic<std::uint64_t>& tickets) {
        const auto last = tickets.load(std::memory_order_acquire);
        const auto first = last > capacity ? last - capacity : 0;
        StorePayload payload{};
        for (auto ticket = last; ticket-- > first;) {
            if (!read(slots[ticket % capacity], ticket, payload)) continue;
            const auto store = decodeStore(ticket, payload);
            for (std::size_t index = 0; index < queries.size(); ++index) {
                const auto& query = queries[index];
                if (store.end <= query.begin || query.end <= store.begin) continue;
                auto& into = found[index];
                if ((store.flags & Reach) != 0) {
                    ++into.reachTotal;
                    if (into.reach.size() < query.newestReach) into.reach.push_back(store);
                } else {
                    ++into.total;
                    if (into.stores.size() < query.newest) into.stores.push_back(store);
                }
            }
        }
    };
    scan(storeSlots(), StoreSlots, storeTickets);
    scan(reachSlots(), ReachSlots, reachTickets);
    for (auto& into : found) {
        std::reverse(into.stores.begin(), into.stores.end());
        std::reverse(into.reach.begin(), into.reach.end());
    }
    return found;
}

WaitSpan Waits(std::uint64_t firstBatch, std::uint64_t lastBatch, std::size_t newest, std::size_t notables) {
    WaitSpan span;
    if (!Enabled()) return span;
    auto* slots = waitSlots();
    const auto last = waitTickets.load(std::memory_order_acquire);
    const auto first = last > WaitSlots ? last - WaitSlots : 0;
    WaitPayload payload{};
    for (auto ticket = last; ticket-- > first;) {
        if (!read(slots[ticket % WaitSlots], ticket, payload)) continue;
        const auto wait = decodeWait(ticket, payload);
        if (wait.batch < firstBatch || wait.batch > lastBatch) continue;
        ++span.total;
        if (static_cast<std::size_t>(wait.kind) < span.counts.size()) ++span.counts[static_cast<std::size_t>(wait.kind)];
        if (span.newest.size() < newest) span.newest.push_back(wait);
        else if (notable(wait.kind) && span.notable.size() < notables) span.notable.push_back(wait);
    }
    std::reverse(span.newest.begin(), span.newest.end());
    std::reverse(span.notable.begin(), span.notable.end());
    return span;
}

std::string StoreLine(const Store& store, std::int64_t now) {
    std::string text = std::string((store.flags & Reach) != 0 ? "#r" : "#") + std::to_string(store.ticket) + " " + relative(store.ns, now) + " " + PathName(store.path);
    text += (store.flags & Cpu) != 0 ? " by the CPU" : " on the GPU";
    if ((store.flags & Reach) != 0) text += ", reach";
    if ((store.flags & Whole) != 0) text += ", whole";
    if ((store.flags & Changed) != 0) text += ", changed bytes";
    text += " " + hexText(store.begin) + "+" + hexText(store.end - store.begin);
    text += " program " + hexText(store.program);
    if (store.path == Path::GpuWriteNote && store.aux != 0) text += " element " + std::to_string(store.aux - 1);
    if (store.path == Path::LabelStore || (store.path == Path::PacketStore && store.aux != 0)) text += std::string(" route ") + LabelRouteName(store.aux);
    text += " batch " + (store.batch != 0 ? std::to_string(store.batch) : std::string("-"));
    text += " queue " + queueText(store.queue);
    text += " submission " + (store.submission != 0 ? std::to_string(store.submission) : std::string("-"));
    if (store.submitted == UnknownSerial && store.completed == UnknownSerial) text += ", no recorder";
    else text += ", batches through " + serialText(store.submitted) + " submitted and " + serialText(store.completed) + " completed";
    if ((store.flags & Completion) != 0) text += ", in a batch completion";
    return text;
}

std::string WaitLine(const Wait& wait, std::int64_t now) {
    std::string text = "#" + std::to_string(wait.ticket) + " " + relative(wait.ns, now) + " ";
    if (wait.kind == WaitKind::Label) {
        text += std::string("label ") + LabelRouteName(wait.writer) + ", queue " + queueText(wait.queue) + " at " + hexText(wait.address) + "+" + hexText(wait.bytes) + " value " + hexText(wait.value);
    } else {
        text += std::string("wait ") + WaitKindName(wait.kind) + ", queue " + queueText(wait.queue) + " on " + hexText(wait.address) + "+" + hexText(wait.bytes) + " ref " + hexText(wait.reference) + " value " + hexText(wait.value);
        if (wait.writer != 0xffffu) text += " writer queue " + hexText(wait.writer);
        if ((wait.flags & Landing) != 0) text += " (landing)";
    }
    text += " batch " + (wait.batch != 0 ? std::to_string(wait.batch) : std::string("-"));
    if (wait.stamp != 0) text += " stamp " + std::to_string(wait.stamp);
    return text;
}

std::string TripText(std::span<const std::pair<std::uint64_t, std::uint64_t>> elements, std::uint64_t program, std::uint64_t batch, std::int64_t now) {
    std::string text;
    if (!Enabled()) return text;
    std::string ranges;
    for (const auto& [first, last] : parsed()) ranges += (ranges.empty() ? "" : ",") + hexText(first) + "+" + hexText(last - first);
    const auto shown = std::min(elements.size(), TripElements);
    const auto recorded = StoresRecorded();
    const auto reached = ReachRecorded();
    char head[480];
    std::snprintf(head, sizeof(head), "loop guard trip of program 0x%llx batch %llu: stores AnyPS5 made over its %zu elements, from %llu recorded over %s (the newest %zu kept) and %llu address-store reach entries (the newest %zu kept)", static_cast<unsigned long long>(program), static_cast<unsigned long long>(batch), elements.size(), static_cast<unsigned long long>(recorded), ranges.c_str(), static_cast<std::size_t>(std::min<std::uint64_t>(recorded, StoreSlots)), static_cast<unsigned long long>(reached), static_cast<std::size_t>(std::min<std::uint64_t>(reached, ReachSlots)));
    text += line(head);
    std::vector<Query> queries;
    for (std::size_t index = 0; index < shown; ++index) queries.push_back({elements[index].first, elements[index].second, TripStores, TripReach});
    const auto found = Collect(queries);
    std::uint64_t firstBatch = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t lastBatch = batch;
    for (std::size_t index = 0; index < shown; ++index) {
        const auto& [first, last] = elements[index];
        const auto& into = found[index];
        char summary[256];
        if (!Intersects(first, last)) {
            std::snprintf(summary, sizeof(summary), "element %zu 0x%llx+0x%llx: outside the APS5_STORE_HISTORY ranges", index, static_cast<unsigned long long>(first), static_cast<unsigned long long>(last - first));
            text += line(summary);
            continue;
        }
        std::snprintf(summary, sizeof(summary), "element %zu 0x%llx+0x%llx: %zu stores (the newest %zu, oldest first), %zu address-store reach entries (the newest %zu after them)", index, static_cast<unsigned long long>(first), static_cast<unsigned long long>(last - first), into.total, into.stores.size(), into.reachTotal, into.reach.size());
        text += line(summary);
        for (const auto& store : into.stores) {
            text += line("  " + StoreLine(store, now));
            if (store.batch != 0) {
                firstBatch = std::min(firstBatch, store.batch);
                lastBatch = std::max(lastBatch, store.batch);
            }
        }
        for (const auto& store : into.reach) text += line("  " + StoreLine(store, now));
    }
    if (elements.size() > shown) text += line(std::to_string(elements.size() - shown) + " more elements not shown");
    if (firstBatch == std::numeric_limits<std::uint64_t>::max()) firstBatch = batch;
    const auto span = Waits(firstBatch, lastBatch, TripWaits, TripNotableWaits);
    std::string counts;
    for (std::size_t kind = 0; kind < span.counts.size(); ++kind) counts += std::string(counts.empty() ? "" : ", ") + WaitKindName(static_cast<WaitKind>(kind)) + " " + std::to_string(span.counts[kind]);
    char waits[256];
    std::snprintf(waits, sizeof(waits), "waits and labels of batches %llu..%llu: %zu (the newest %zu, oldest first; %llu recorded, the newest %zu kept); ", static_cast<unsigned long long>(firstBatch), static_cast<unsigned long long>(lastBatch), span.total, span.newest.size(), static_cast<unsigned long long>(WaitsRecorded()), static_cast<std::size_t>(std::min<std::uint64_t>(WaitsRecorded(), WaitSlots)));
    text += line(waits + counts);
    for (const auto& wait : span.newest) text += line("  " + WaitLine(wait, now));
    if (!span.notable.empty()) {
        text += line("older store-ordered, late-trusted, held-at-submit and timeout waits of those batches: " + std::to_string(span.notable.size()));
        for (const auto& wait : span.notable) text += line("  " + WaitLine(wait, now));
    }
    return text;
}

std::string PrintTrip(std::span<const std::pair<std::uint64_t, std::uint64_t>> elements, std::uint64_t program, std::uint64_t batch) {
    if (!Enabled()) return {};
    static std::atomic<unsigned> trips{0};
    const auto trip = trips.fetch_add(1, std::memory_order_relaxed);
    if (trip >= MaxTrips) {
        if (trip == MaxTrips) std::fprintf(stderr, "[store history] not printed: the first %u loop guard trips of this run were printed\n", MaxTrips);
        return {};
    }
    const auto now = Now();
    auto text = TripText(elements, program, batch, now);
    if (SummaryEnabled()) text += SummaryText(Summaries(), ReachSummaries(), elements, program, batch, now);
    if (KernelAmprHistoryEnabled_nid_no_patch()) {
        for (const auto& [first, last] : parsed()) text += KernelAmprHistoryText_nid_no_patch(first, last, TripAmprEntries);
    }
    std::fputs(text.c_str(), stderr);
    std::fflush(stderr);
    return text;
}

}
