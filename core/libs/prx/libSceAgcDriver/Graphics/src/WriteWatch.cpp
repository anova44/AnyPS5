#include "prx/libSceAgcDriver/Graphics/include/WriteWatch.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Execution/include/Mutex.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Recorder.hpp"
#include "prx/libc/include/HostThreadSlot.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace AgcDriver::Graphics::WriteWatch {

namespace {

struct OriginTag {};
using OriginSlot = HostThreadSlot<const Origin*, OriginTag>;

std::string_view trim(std::string_view text) {
    const auto begin = text.find_first_not_of(" \t");
    return begin == std::string_view::npos ? std::string_view{} : text.substr(begin, text.find_last_not_of(" \t") - begin + 1);
}

const std::vector<std::uint64_t>& programs() {
    static const std::vector<std::uint64_t> parsed = [] {
        std::vector<std::uint64_t> listed;
        const char* value = std::getenv("APS5_WATCH_WRITES_PROGRAMS");
        const std::string_view text = value != nullptr ? trim(value) : std::string_view{};
        if (text.empty()) return listed;
        for (std::size_t begin = 0; begin <= text.size();) {
            const auto end = std::min(text.find(',', begin), text.size());
            const std::string entry(trim(text.substr(begin, end - begin)));
            char* parsedEnd = nullptr;
            errno = 0;
            const auto address = std::strtoull(entry.c_str(), &parsedEnd, 16);
            if (entry.empty() || entry.find_first_not_of("0123456789abcdefABCDEFxX") != std::string::npos || parsedEnd != entry.c_str() + entry.size() || errno == ERANGE) {
                throw std::runtime_error("APS5_WATCH_WRITES_PROGRAMS=\"" + std::string(value) + "\": \"" + entry + "\" is not a hex program address; the value is a comma-separated list of hex code addresses, such as 7a0000,0x7b0000");
            }
            listed.push_back(address);
            begin = end + 1;
        }
        std::sort(listed.begin(), listed.end());
        listed.erase(std::unique(listed.begin(), listed.end()), listed.end());
        return listed;
    }();
    return parsed;
}

struct Window {
    std::uint64_t offset = 0;
    std::uint64_t bytes = 0;
};

std::uint64_t windowNumber(const std::string& value, std::string_view text) {
    const std::string entry(trim(text));
    char* parsedEnd = nullptr;
    errno = 0;
    const auto number = std::strtoull(entry.c_str(), &parsedEnd, 16);
    if (entry.empty() || entry.find_first_not_of("0123456789abcdefABCDEFxX") != std::string::npos || parsedEnd != entry.c_str() + entry.size() || errno == ERANGE) {
        throw std::runtime_error("APS5_WATCH_WRITES_STAMP_WINDOW=\"" + value + "\": \"" + entry + "\" is not a hex number; the value is <hex offset>+<hex bytes> into each stamped element, such as 1000+800");
    }
    return number;
}

const std::optional<Window>& stampWindow() {
    static const std::optional<Window> parsed = []() -> std::optional<Window> {
        const char* value = std::getenv("APS5_WATCH_WRITES_STAMP_WINDOW");
        const std::string_view text = value != nullptr ? trim(value) : std::string_view{};
        if (text.empty()) return std::nullopt;
        const auto plus = text.find('+');
        if (plus == std::string_view::npos || text.find('+', plus + 1) != std::string_view::npos) {
            throw std::runtime_error("APS5_WATCH_WRITES_STAMP_WINDOW=\"" + std::string(value) + "\": the value is <hex offset>+<hex bytes> into each stamped element, such as 1000+800");
        }
        const Window window{windowNumber(value, text.substr(0, plus)), windowNumber(value, text.substr(plus + 1))};
        if (window.bytes == 0) throw std::runtime_error("APS5_WATCH_WRITES_STAMP_WINDOW=\"" + std::string(value) + "\": the window is empty");
        return window;
    }();
    return parsed;
}

using Key = std::tuple<std::uint8_t, std::uint64_t, std::uint64_t>;

struct Entry {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    Kind kind = Kind::Element;
    Watcher watcher;
    std::uint64_t sequence = 0;
    std::uint64_t generation = 0;
};

struct Signature {
    Key key;
    const char* path;
    const char* detail;
    const char* origin;
    std::uint64_t program;
    std::int64_t element;
    bool operator==(const Signature&) const = default;
};

std::uint64_t mixed(std::uint64_t hash, std::uint64_t value) {
    hash ^= value;
    return hash * 1099511628211ull;
}

struct SignatureHash {
    std::size_t operator()(const Signature& signature) const noexcept {
        std::uint64_t hash = 14695981039346656037ull;
        hash = mixed(hash, std::get<0>(signature.key));
        hash = mixed(hash, std::get<1>(signature.key));
        hash = mixed(hash, std::get<2>(signature.key));
        hash = mixed(hash, reinterpret_cast<std::uintptr_t>(signature.path));
        hash = mixed(hash, reinterpret_cast<std::uintptr_t>(signature.detail));
        hash = mixed(hash, reinterpret_cast<std::uintptr_t>(signature.origin));
        hash = mixed(hash, signature.program);
        return static_cast<std::size_t>(mixed(hash, static_cast<std::uint64_t>(signature.element)));
    }
};

struct StampKey {
    std::uint64_t program;
    std::uint32_t element;
    std::uint64_t address;
    std::uint64_t bytes;
    bool operator==(const StampKey&) const = default;
};

struct StampHash {
    std::size_t operator()(const StampKey& key) const noexcept {
        std::uint64_t hash = 14695981039346656037ull;
        hash = mixed(hash, key.program);
        hash = mixed(hash, key.element);
        hash = mixed(hash, key.address);
        return static_cast<std::size_t>(mixed(hash, key.bytes));
    }
};

struct Table {
    AgcDriver::Mutex mutex;
    std::map<Key, Entry> entries;
    std::array<std::map<std::uint64_t, Key>, 2> order;
    std::uint64_t sequence = 0;
    std::uint64_t evicted = 0;
    bool dirty = true;
    std::vector<const Entry*> sorted;
    std::vector<std::uint64_t> ends;
    std::size_t leaves = 0;
    std::unordered_set<Signature, SignatureHash> seen;
    std::unordered_map<StampKey, std::uint64_t, StampHash> stamps;
    std::size_t lines = 0;
    std::size_t spaceLines = 0;
    std::size_t stampLines = 0;
    bool capNoted = false;
    bool stampCapNoted = false;
    std::vector<std::string> printed;
    std::uint64_t writes = 0;
    std::uint64_t shown = 0;
    std::uint64_t repeats = 0;
    std::uint64_t capped = 0;
    std::int64_t summaryAt = 0;
};

Table& table() {
    static Table instance;
    return instance;
}

std::atomic<std::uint64_t> lowest{std::numeric_limits<std::uint64_t>::max()};
std::atomic<std::uint64_t> highest{0};

std::int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool mayOverlap(std::uint64_t begin, std::uint64_t end) {
    const auto high = highest.load(std::memory_order_acquire);
    return high != 0 && begin < high && lowest.load(std::memory_order_acquire) < end;
}

void rebuild(Table& t) {
    t.sorted.clear();
    for (const auto& [key, entry] : t.entries) t.sorted.push_back(&entry);
    std::sort(t.sorted.begin(), t.sorted.end(), [](const Entry* left, const Entry* right) { return left->begin < right->begin; });
    t.leaves = std::bit_ceil(std::max<std::size_t>(t.sorted.size(), 1));
    t.ends.assign(2 * t.leaves, 0);
    std::uint64_t low = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t high = 0;
    for (std::size_t index = 0; index < t.sorted.size(); ++index) {
        t.ends[t.leaves + index] = t.sorted[index]->end;
        low = std::min(low, t.sorted[index]->begin);
        high = std::max(high, t.sorted[index]->end);
    }
    for (std::size_t node = t.leaves - 1; node >= 1; --node) t.ends[node] = std::max(t.ends[2 * node], t.ends[2 * node + 1]);
    lowest.store(low, std::memory_order_release);
    highest.store(high, std::memory_order_release);
    t.dirty = false;
}

void visit(const Table& t, std::size_t node, std::size_t low, std::size_t high, std::size_t limit, std::uint64_t begin, std::vector<const Entry*>& out) {
    if (low >= limit || t.ends[node] <= begin) return;
    if (high - low == 1) {
        out.push_back(t.sorted[low]);
        return;
    }
    const auto middle = low + (high - low) / 2;
    visit(t, 2 * node, low, middle, limit, begin, out);
    visit(t, 2 * node + 1, middle, high, limit, begin, out);
}

void overlapping(Table& t, std::uint64_t begin, std::uint64_t end, std::vector<const Entry*>& out) {
    if (t.dirty) rebuild(t);
    if (t.sorted.empty()) return;
    const auto limit = static_cast<std::size_t>(std::lower_bound(t.sorted.begin(), t.sorted.end(), end, [](const Entry* entry, std::uint64_t value) { return entry->begin < value; }) - t.sorted.begin());
    visit(t, 1, 0, t.leaves, limit, begin, out);
}

void print(Table& t, const std::string& line) {
    std::fprintf(stderr, "%s\n", line.c_str());
    if (t.printed.size() < 2 * MaxLines) t.printed.push_back(line);
}

void noteCap(Table& t) {
    ++t.capped;
    if (t.capNoted) return;
    t.capNoted = true;
    char text[256];
    std::snprintf(text, sizeof(text), "[watch] line cap reached: at most %zu write lines (%zu of them for address-space ranges) are printed; later writes are only counted in the summary lines", MaxLines, MaxSpaceLines);
    print(t, text);
}

std::string hex(std::uint64_t value) {
    char text[24];
    std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(value));
    return text;
}

std::string lineOf(const Entry& entry, const Write& write, const std::string& extra) {
    std::string line = "[watch] " + hex(entry.begin) + "+" + hex(entry.end - entry.begin) + " watched by program " + hex(entry.watcher.program) + " (batch " + std::to_string(entry.watcher.batch) + ", token " + std::to_string(entry.watcher.token) + ", ";
    line += entry.kind == Kind::Element ? "element " + std::to_string(entry.watcher.element) : std::string("address space");
    line += ") written by ";
    line += write.path;
    if (write.detail != nullptr) line += std::string(" (") + write.detail + ")";
    if (write.origin != nullptr) line += std::string(" of ") + write.origin;
    if (write.program != 0) line += " program " + hex(write.program);
    if (write.element >= 0) line += " element " + std::to_string(write.element);
    if (write.program != 0 && write.program == entry.watcher.program) line += " (self)";
    line += extra;
    line += " range " + hex(write.begin) + "+" + hex(write.end - write.begin) + " batch " + (write.batch != 0 ? std::to_string(write.batch) : std::string("-"));
    return line;
}

void emit(Table& t, const Entry& entry, const Write& write, const More& more) {
    ++t.writes;
    const Signature signature{{static_cast<std::uint8_t>(entry.kind), entry.begin, entry.end}, write.path, write.detail, write.origin, write.program, write.element};
    if (t.seen.size() >= MaxSignatures) t.seen.clear();
    if (!t.seen.insert(signature).second) {
        ++t.repeats;
        return;
    }
    const bool space = entry.kind == Kind::Space;
    if (t.lines >= MaxLines || (space && t.spaceLines >= MaxSpaceLines)) {
        noteCap(t);
        return;
    }
    print(t, lineOf(entry, write, more ? more(entry.watcher) : std::string()));
    ++t.lines;
    if (space) ++t.spaceLines;
    ++t.shown;
}

void summary(Table& t, std::int64_t now) {
    std::size_t spaces = 0;
    for (const auto& [key, entry] : t.entries) {
        if (entry.kind == Kind::Space) ++spaces;
    }
    char text[400];
    std::snprintf(text, sizeof(text), "[watch] summary: %llu writes into watched ranges since the last summary (%llu lines printed, %llu repeats of a printed writer, %llu past the line cap); %zu element ranges and %zu address-space ranges watched, %llu evicted so far", static_cast<unsigned long long>(t.writes), static_cast<unsigned long long>(t.shown), static_cast<unsigned long long>(t.repeats), static_cast<unsigned long long>(t.capped), t.entries.size() - spaces, spaces, static_cast<unsigned long long>(t.evicted));
    print(t, text);
    t.writes = 0;
    t.shown = 0;
    t.repeats = 0;
    t.capped = 0;
    t.summaryAt = now;
}

void summaryIfDue(Table& t) {
    const auto now = nowMs();
    if (t.summaryAt == 0) {
        t.summaryAt = now;
        return;
    }
    if (now - t.summaryAt < SummaryMilliseconds) return;
    if (t.writes == 0) {
        t.summaryAt = now;
        return;
    }
    summary(t, now);
}

}

void CheckSettings() {
    static_cast<void>(programs());
    static_cast<void>(stampWindow());
    StoreHistory::CheckSettings();
    if (Tracking()) GuestMemory::SetGuestLabelStoreHook([](std::uint64_t address, std::size_t bytes) { ReportStore(StoreHistory::Path::GuestLabelStore, "guest label store", "by the CPU through AgcDriverStoreGuestLabel", address, bytes); });
}

bool Enabled() {
    return !programs().empty();
}

bool Tracking() {
    return Enabled() || StoreHistory::Enabled();
}

bool Listed(std::uint64_t program) {
    const auto& listed = programs();
    return program != 0 && std::binary_search(listed.begin(), listed.end(), program);
}

bool Watches(std::uint64_t begin, std::uint64_t end) {
    if (!Enabled() || end <= begin || !mayOverlap(begin, end)) return false;
    auto& t = table();
    std::lock_guard lock(t.mutex);
    std::vector<const Entry*> hits;
    overlapping(t, begin, end, hits);
    return !hits.empty();
}

void Watch(std::uint64_t begin, std::uint64_t end, Kind kind, const Watcher& watcher) {
    if (!Enabled() || end <= begin) return;
    auto& t = table();
    const Key key{static_cast<std::uint8_t>(kind), begin, end};
    const auto slot = static_cast<std::size_t>(kind);
    bool existed = false;
    Watcher previous;
    std::uint64_t previousGeneration = 0;
    {
        std::lock_guard lock(t.mutex);
        if (const auto found = t.entries.find(key); found != t.entries.end()) {
            existed = true;
            previous = found->second.watcher;
            previousGeneration = found->second.generation;
        }
    }
    bool cpuStore = false;
    std::uint64_t generation = 0;
    if (kind == Kind::Element) {
        const auto bytes = static_cast<std::size_t>(end - begin);
        cpuStore = existed && previousGeneration != 0 && GuestMemory::CpuWroteSince(begin, bytes, previousGeneration);
        generation = GuestMemory::CollectWritesUncached(begin, bytes);
    }
    std::lock_guard lock(t.mutex);
    if (cpuStore) {
        Entry stored{begin, end, kind, previous, 0, 0};
        stored.watcher.begin = begin;
        stored.watcher.end = end;
        emit(t, stored, Write{"guest CPU store", "write watch", nullptr, 0, -1, begin, end, watcher.batch}, [&](const Watcher&) { return ", found when program " + hex(watcher.program) + " watched the range again"; });
    }
    auto [found, inserted] = t.entries.try_emplace(key);
    auto& entry = found->second;
    if (!inserted) t.order[slot].erase(entry.sequence);
    entry = Entry{begin, end, kind, watcher, ++t.sequence, generation};
    entry.watcher.begin = begin;
    entry.watcher.end = end;
    t.order[slot][entry.sequence] = key;
    if (inserted) {
        t.dirty = true;
        const auto capacity = kind == Kind::Element ? MaxElementRanges : MaxSpaceRanges;
        while (t.order[slot].size() > capacity) {
            const auto oldest = t.order[slot].begin();
            t.entries.erase(oldest->second);
            t.order[slot].erase(oldest);
            ++t.evicted;
        }
        if (begin < lowest.load(std::memory_order_relaxed)) lowest.store(begin, std::memory_order_release);
        if (end > highest.load(std::memory_order_relaxed)) highest.store(end, std::memory_order_release);
    }
    summaryIfDue(t);
}

OriginScope::OriginScope(const Origin& origin) : origin(origin), previous(OriginSlot::Get()) {
    OriginSlot::Set(&this->origin);
}

OriginScope::~OriginScope() {
    OriginSlot::Set(previous);
}

Origin CurrentOrigin() {
    const auto* origin = OriginSlot::Get();
    return origin != nullptr ? *origin : Origin{};
}

void Report(const Write& write, const More& more) {
    StoreHistory::Note(write.history, write.flags, write.begin, write.end, write.program, write.batch, write.aux);
    if (!Enabled() || write.end <= write.begin || !mayOverlap(write.begin, write.end)) return;
    auto& t = table();
    std::lock_guard lock(t.mutex);
    std::vector<const Entry*> hits;
    overlapping(t, write.begin, write.end, hits);
    for (const auto* entry : hits) emit(t, *entry, write, more);
    summaryIfDue(t);
}

void ReportStore(StoreHistory::Path history, const char* path, const char* detail, std::uint64_t begin, std::uint64_t bytes, const More& more, std::uint8_t flags) {
    if (bytes == 0) return;
    const bool recorded = StoreHistory::Intersects(begin, begin + bytes);
    const bool watched = Enabled() && Watches(begin, begin + bytes);
    if (!recorded && !watched) return;
    const auto origin = CurrentOrigin();
    const auto batch = RecorderBatch();
    if (recorded) StoreHistory::Note(history, flags, begin, begin + bytes, origin.program, batch);
    if (watched) Report({path, detail, origin.kind, origin.program, -1, begin, begin + bytes, batch}, more);
}

void NoteStore(StoreHistory::Path history, std::uint64_t begin, std::uint64_t bytes, std::uint32_t aux) {
    if (bytes == 0 || !StoreHistory::Intersects(begin, begin + bytes)) return;
    StoreHistory::Note(history, StoreHistory::Cpu, begin, begin + bytes, CurrentOrigin().program, RecorderBatch(), aux);
}

std::uint64_t RecorderBatch() {
    const auto* recorder = Recorder::Active();
    if (recorder == nullptr) return 0;
    return GuestMemory::GpuMutex().HeldByThisThread() ? recorder->OpenSerial() : recorder->SubmittedSerial() + 1;
}

std::string Landing(std::uint64_t watchedBatch) {
    const auto* recorder = Recorder::Active();
    if (recorder == nullptr) return ", landed on the CPU without a recorder";
    const auto submitted = recorder->Submissions();
    const auto completed = recorder->CompletedThrough();
    const char* relative = watchedBatch <= completed ? "after the watching batch completed" : watchedBatch <= submitted ? "while the watching batch was in flight" : "while the watching batch was not submitted yet";
    char text[256];
    std::snprintf(text, sizeof(text), ", landed on the CPU %s with batches through %llu submitted and through %llu completed, %s", Recorder::InCompletion() ? "in a batch completion" : "outside batch completions", static_cast<unsigned long long>(submitted), static_cast<unsigned long long>(completed), relative);
    return text;
}

std::string PacketText() {
    const auto tag = GuestMemory::CurrentPacket();
    if (tag.opcode == GuestMemory::NoPacket) return {};
    const char* name = nullptr;
    switch (tag.opcode) {
        case 0x15: name = "DISPATCH_DIRECT"; break;
        case 0x16: name = "DISPATCH_INDIRECT"; break;
        case 0x37: name = "WRITE_DATA"; break;
        case 0x40: name = "COPY_DATA"; break;
        case 0x45: name = "COND_WRITE"; break;
        case 0x46: name = "EVENT_WRITE"; break;
        case 0x49: name = "RELEASE_MEM"; break;
        case 0x50: name = "DMA_DATA"; break;
        case 0x83: name = "DUMP_CONST_RAM"; break;
        case 0xffff: name = "flip"; break;
        default: break;
    }
    char text[96];
    if (name != nullptr) std::snprintf(text, sizeof(text), ", packet %s on queue 0x%x", name, tag.queue);
    else std::snprintf(text, sizeof(text), ", packet 0x%x on queue 0x%x", tag.opcode, tag.queue);
    return text;
}

std::size_t ChangedBytes(std::span<const std::byte> current, std::span<const std::byte> original) {
    const auto bytes = std::min(current.size(), original.size());
    std::size_t changed = 0;
    for (std::size_t index = 0; index < bytes; ++index) {
        if (current[index] != original[index]) ++changed;
    }
    return changed;
}

std::string ChangedText(std::uint64_t begin, std::span<const std::byte> current, std::span<const std::byte> original, const Watcher& watcher) {
    const auto bytes = std::min(current.size(), original.size());
    const auto first = static_cast<std::size_t>(std::clamp(watcher.begin, begin, begin + bytes) - begin);
    const auto last = static_cast<std::size_t>(std::clamp(watcher.end, begin, begin + bytes) - begin);
    const auto inside = first < last ? ChangedBytes(current.subspan(first, last - first), original.subspan(first, last - first)) : 0;
    return ", " + std::to_string(ChangedBytes(current, original)) + " bytes changed, " + std::to_string(inside) + " of them in the watched range";
}

void Stamp(const Watcher& watcher, std::uint64_t address, std::uint64_t bytes, std::span<const std::byte> copied) {
    if (!Enabled() || copied.empty()) return;
    const auto& window = stampWindow();
    if (window.has_value()) copied = window->offset < copied.size() ? copied.subspan(static_cast<std::size_t>(window->offset), static_cast<std::size_t>(std::min<std::uint64_t>(window->bytes, copied.size() - window->offset))) : std::span<const std::byte>{};
    if (copied.empty()) return;
    std::uint64_t hash = 14695981039346656037ull;
    for (const auto byte : copied) hash = mixed(hash, std::to_integer<std::uint64_t>(byte));
    auto& t = table();
    std::lock_guard lock(t.mutex);
    const StampKey key{watcher.program, watcher.element, address, bytes};
    if (t.stamps.size() >= MaxStamps && !t.stamps.contains(key)) t.stamps.clear();
    const auto [found, inserted] = t.stamps.try_emplace(key, hash);
    if (!inserted && found->second == hash) return;
    found->second = hash;
    if (t.stampLines >= MaxStampLines) {
        if (!t.stampCapNoted) {
            t.stampCapNoted = true;
            char text[160];
            std::snprintf(text, sizeof(text), "[watch] stamp line cap reached: at most %zu stamp lines are printed; later stamps are not printed", MaxStampLines);
            print(t, text);
        }
        return;
    }
    char over[64];
    if (window.has_value()) std::snprintf(over, sizeof(over), "the 0x%zx bytes at +0x%llx", copied.size(), static_cast<unsigned long long>(window->offset));
    else std::snprintf(over, sizeof(over), "the first 0x%zx bytes", copied.size());
    char text[360];
    std::snprintf(text, sizeof(text), "[watch] stamp 0x%llx+0x%llx program 0x%llx (batch %llu, token %u, element %u): fnv1a64 0x%016llx over %s as the dispatch left them", static_cast<unsigned long long>(address), static_cast<unsigned long long>(bytes), static_cast<unsigned long long>(watcher.program), static_cast<unsigned long long>(watcher.batch), watcher.token, watcher.element, static_cast<unsigned long long>(hash), over);
    print(t, text);
    ++t.stampLines;
}

void PrintSummary() {
    if (!Enabled()) return;
    auto& t = table();
    std::lock_guard lock(t.mutex);
    summary(t, nowMs());
}

std::vector<std::string> Lines() {
    auto& t = table();
    std::lock_guard lock(t.mutex);
    return t.printed;
}

}
