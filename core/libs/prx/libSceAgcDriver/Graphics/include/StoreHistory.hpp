#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_STOREHISTORY_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_STOREHISTORY_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace AgcDriver::Graphics::StoreHistory {

constexpr std::size_t StoreSlots = std::size_t{1} << 20u;
constexpr std::size_t ReachSlots = std::size_t{1} << 18u;
constexpr std::size_t WaitSlots = std::size_t{1} << 18u;
constexpr std::uint64_t UnknownSerial = ~std::uint64_t{0};
constexpr std::size_t MaxRanges = 16;
constexpr std::size_t TripStores = 512;
constexpr std::size_t TripReach = 64;
constexpr std::size_t TripWaits = 1024;
constexpr std::size_t TripNotableWaits = 256;
constexpr std::size_t TripElements = 32;
constexpr std::size_t TripAmprEntries = 512;
constexpr unsigned MaxTrips = 8;
constexpr std::size_t SummaryWays = 8;
constexpr std::size_t SummarySets = std::size_t{1} << 19u;
constexpr std::size_t SummaryRecords = SummarySets * SummaryWays;
constexpr std::size_t ReachSummarySets = 512;
constexpr std::size_t TripSummaryRecords = 2048;
constexpr std::size_t TripSummaryWriters = 64;
constexpr std::size_t TripSummaryReach = 64;
constexpr std::size_t TripSummaryLines = 8192;
constexpr unsigned SummarySpins = 64;

enum class Path : std::uint8_t {
    None,
    GpuWriteNote,
    GpuWriteOutside,
    GpuAddressStores,
    StagedCopyBackChanged,
    StagedCopyBackWhole,
    CarriedShadowTake,
    CarriedShadowPublish,
    CpuWriteBackHeapMirror,
    CpuWriteBackImageMirror,
    CpuWriteBackCopy,
    CpuWriteBackSparseCopy,
    CpuWriteBackStaging,
    LabelStore,
    LabelCompletionStore,
    GuestLabelStore,
    PacketStore,
    PacketOnCpu,
    DmaCopy,
    CopyHle,
    BufferFill,
    RecordStore,
    UnitShadowPublish,
    ImageStoreBack,
    ColorStoreBack,
    ColorPublication,
    DepthPublication,
    DccKeyStore,
    HtileFill,
    HtileClear,
    HtileExpansion,
    CmaskClear,
    CmaskExpansion,
    ColorClear,
    OcclusionDump,
    Count
};

enum Flag : std::uint8_t {
    Cpu = 1u,
    Reach = 2u,
    Whole = 4u,
    Changed = 8u,
    Completion = 16u,
};

enum class WaitKind : std::uint8_t {
    Satisfied,
    Polled,
    StoreOrdered,
    LabelTable,
    LateTrusted,
    PipelineLabel,
    HeldAtSubmit,
    Timeout,
    Settled,
    Label,
    Count
};

enum WaitFlag : std::uint8_t {
    Landing = 1u,
    Wide = 2u,
};

struct Store {
    std::uint64_t ticket = 0;
    std::int64_t ns = 0;
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    std::uint64_t program = 0;
    std::uint64_t batch = 0;
    std::uint64_t submission = 0;
    std::uint64_t submitted = UnknownSerial;
    std::uint64_t completed = UnknownSerial;
    std::uint32_t queue = 0xffffu;
    Path path = Path::None;
    std::uint8_t flags = 0;
    std::uint32_t aux = 0;
};

struct Wait {
    std::uint64_t ticket = 0;
    std::int64_t ns = 0;
    std::uint64_t address = 0;
    std::uint64_t reference = 0;
    std::uint64_t value = 0;
    std::uint64_t batch = 0;
    std::uint64_t stamp = 0;
    std::uint32_t queue = 0xffffu;
    std::uint32_t writer = 0xffffu;
    WaitKind kind = WaitKind::Satisfied;
    std::uint8_t flags = 0;
    std::uint32_t bytes = 0;
};

using Ranges = std::vector<std::pair<std::uint64_t, std::uint64_t>>;

void CheckSettings();
bool Enabled();
const Ranges& Configured();
bool Intersects(std::uint64_t begin, std::uint64_t end);

void Note(Path path, std::uint8_t flags, std::uint64_t begin, std::uint64_t end, std::uint64_t program, std::uint64_t batch, std::uint32_t aux = 0);
void NoteWait(WaitKind kind, std::uint32_t queue, std::uint32_t writer, std::uint64_t address, std::size_t bytes, std::uint64_t reference, std::uint64_t value, std::uint64_t stamp, std::uint8_t flags);
void NoteLabel(int route, std::uint32_t queue, std::uint64_t address, std::span<const std::byte> bytes, std::uint64_t batch, std::uint64_t stamp);
void SetSubmission(std::uint64_t serial);
std::uint64_t Submission();

const char* PathName(Path path);
const char* WaitKindName(WaitKind kind);
const char* LabelRouteName(std::uint32_t route);
std::uint64_t StoresRecorded();
std::uint64_t ReachRecorded();
std::uint64_t WaitsRecorded();

struct Query {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    std::size_t newest = TripStores;
    std::size_t newestReach = TripReach;
};

struct Found {
    std::vector<Store> stores;
    std::vector<Store> reach;
    std::size_t total = 0;
    std::size_t reachTotal = 0;
};

std::vector<Found> Collect(std::span<const Query> queries);

struct WaitSpan {
    std::vector<Wait> newest;
    std::vector<Wait> notable;
    std::array<std::size_t, static_cast<std::size_t>(WaitKind::Count)> counts{};
    std::size_t total = 0;
};

WaitSpan Waits(std::uint64_t firstBatch, std::uint64_t lastBatch, std::size_t newest, std::size_t notable);

std::string StoreLine(const Store& store, std::int64_t now);
std::string WaitLine(const Wait& wait, std::int64_t now);
std::string TripText(std::span<const std::pair<std::uint64_t, std::uint64_t>> elements, std::uint64_t program, std::uint64_t batch, std::int64_t now);
std::string PrintTrip(std::span<const std::pair<std::uint64_t, std::uint64_t>> elements, std::uint64_t program, std::uint64_t batch);
std::int64_t Now();

struct Moment {
    std::int64_t ns = 0;
    std::uint64_t batch = 0;
    std::uint64_t submission = 0;
    std::uint64_t submitted = UnknownSerial;
    std::uint64_t completed = UnknownSerial;
    std::uint32_t queue = 0xffffu;
};

struct Summary {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    std::uint64_t program = 0;
    Path path = Path::None;
    std::uint8_t flags = 0;
    std::uint32_t aux = 0;
    std::uint64_t count = 0;
    Moment first;
    Moment last;
};

class SummaryTable {
public:
    explicit SummaryTable(std::size_t sets);
    ~SummaryTable();
    SummaryTable(const SummaryTable&) = delete;
    SummaryTable& operator=(const SummaryTable&) = delete;
    void Add(const Store& store);
    void Visit(const std::function<void(const Summary&)>& visit) const;
    std::size_t Capacity() const;
    std::uint64_t Kept() const;
    std::uint64_t Evicted() const;
    std::uint64_t EvictedStores() const;
    std::int64_t NewestEvicted() const;

private:
    struct State;
    std::unique_ptr<State> state;
};

bool SummaryEnabled();
SummaryTable& Summaries();
SummaryTable& ReachSummaries();
std::string SummaryLine(const Summary& summary, std::uint64_t program, std::uint64_t batch, std::int64_t now);
std::string SummaryText(const SummaryTable& table, const SummaryTable& reach, std::span<const std::pair<std::uint64_t, std::uint64_t>> elements, std::uint64_t program, std::uint64_t batch, std::int64_t now);

}

#endif
