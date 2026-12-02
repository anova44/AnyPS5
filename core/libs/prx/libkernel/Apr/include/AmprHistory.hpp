#ifndef CORE_LIBS_PRX_LIBKERNEL_APR_INCLUDE_AMPRHISTORY_HPP
#define CORE_LIBS_PRX_LIBKERNEL_APR_INCLUDE_AMPRHISTORY_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace AmprHistory {

constexpr std::size_t Capacity = std::size_t{1} << 18u;
constexpr std::size_t PrintedAtEnd = 4096;
constexpr std::size_t Counters = 256;

enum class Op : std::uint8_t {
    Submit,
    Complete,
    ReadFile,
    WaitOnCounter,
    WaitOnAddress,
    WaitDeferred,
    WriteCounter,
    WriteAddress,
    WriteAddressFromCounter,
    WriteAddressFromTime,
    AmmMap,
    AmmMapDirect,
    AmmUnmap,
    AmmRemap,
    AmmMultiMap,
    AmmRemapIntoPrt,
    AmmMapAsPrt,
    AmmUnmapToPrt,
    AmmAllocatePrt,
    AmmProtect,
    MapRun,
    WindowMapDirect,
    WindowMapZero,
    WindowReserve,
    WindowUnmap,
    WindowProtect,
    Count
};

enum Flag : std::uint32_t {
    Amm = 1u,
    Queued = 2u,
    Running = 4u,
    Inline = 8u,
    PendingAmmWrite = 16u,
    InWindow = 32u,
    Waited = 64u,
    Threw = 128u,
};

struct Entry {
    std::uint64_t sequence = 0;
    std::int64_t ns = 0;
    Op op = Op::Submit;
    std::uint32_t flags = 0;
    std::uint32_t id = 0;
    std::int32_t status = 0;
    std::uint64_t address = 0;
    std::uint64_t size = 0;
    std::uint64_t a = 0;
    std::uint64_t b = 0;
    std::uint64_t c = 0;
};

bool Enabled();
void Note(Entry entry);

class Scope {
public:
    Scope(bool amm, std::uint32_t id);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    bool active;
    bool amm = false;
    std::uint32_t id = 0;
    int exceptions = 0;
    bool previousAmm = false;
    std::uint32_t previousId = 0;
};

bool InAmm();
void QueueCounterWrites(const std::uint8_t* base, std::uint32_t bytes, std::uint32_t id);
void RanCounterWrite(std::uint32_t counter, std::uint8_t access);
void RetireCounterWrites(std::uint32_t id);
bool QueuedCounterWrite(std::uint32_t counter);

class WindowChange {
public:
    WindowChange(Op op, const void* const* address, std::size_t bytes, std::uint64_t extra);
    ~WindowChange();
    WindowChange(const WindowChange&) = delete;
    WindowChange& operator=(const WindowChange&) = delete;
    int Result(int result);

private:
    bool active;
    bool returned = false;
    int result = 0;
    Op op;
    const void* const* address;
    std::uint64_t requested = 0;
    std::size_t bytes;
    std::uint64_t extra;
    std::uint64_t previous = 0;
};

const char* OpName(Op op);
std::vector<Entry> Entries();
std::string Line(const Entry& entry, std::int64_t now);
std::string Text(std::uint64_t begin, std::uint64_t end, std::size_t newest);
std::string Newest(std::size_t newest);

}

extern "C" bool KernelAmprHistoryEnabled_nid_no_patch();
extern "C" std::string KernelAmprHistoryText_nid_no_patch(std::uint64_t begin, std::uint64_t end, std::size_t newest);
extern "C" std::string KernelAmprHistoryNewest_nid_no_patch(std::size_t newest);

#endif
