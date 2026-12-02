#include "prx/libSceAgcDriver/Graphics/include/StoreHistory.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Recorder.hpp"
#include "prx/libSceAgcDriver/Graphics/include/WriteWatch.hpp"
#include "prx/libkernel/Apr/include/AmprHistory.hpp"
#include "prx/libc/include/HostThreadSlot.hpp"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string_view>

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

}

void CheckSettings() {
    static_cast<void>(parsed());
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
    const auto packed = (completion ? std::uint64_t{0xffffu} : currentQueue()) | (std::uint64_t{static_cast<std::uint8_t>(path)} << 16u) | (std::uint64_t{flags} << 24u) | (std::uint64_t{aux} << 32u);
    const StorePayload payload{static_cast<std::uint64_t>(Now()), begin, end, program, batch, completion ? 0 : SubmissionSlot::Get(), packed, submitted, completed};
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
    auto text = TripText(elements, program, batch, Now());
    if (KernelAmprHistoryEnabled_nid_no_patch()) {
        for (const auto& [first, last] : parsed()) text += KernelAmprHistoryText_nid_no_patch(first, last, TripAmprEntries);
    }
    std::fputs(text.c_str(), stderr);
    std::fflush(stderr);
    return text;
}

}
