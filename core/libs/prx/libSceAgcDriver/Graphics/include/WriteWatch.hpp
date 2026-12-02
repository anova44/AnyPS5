#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_WRITEWATCH_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_WRITEWATCH_HPP

#include "prx/libSceAgcDriver/Graphics/include/StoreHistory.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace AgcDriver::Graphics::WriteWatch {

constexpr std::size_t MaxElementRanges = 4096;
constexpr std::size_t MaxSpaceRanges = 1024;
constexpr std::size_t MaxLines = 4096;
constexpr std::size_t MaxSpaceLines = 1024;
constexpr std::size_t MaxSignatures = 65536;
constexpr std::size_t MaxStamps = 4096;
constexpr std::size_t MaxStampLines = 4096;
constexpr std::int64_t SummaryMilliseconds = 10000;

void CheckSettings();
bool Enabled();
bool Tracking();
bool Listed(std::uint64_t program);
bool Watches(std::uint64_t begin, std::uint64_t end);

enum class Kind : std::uint8_t { Element, Space };

struct Watcher {
    std::uint64_t program = 0;
    std::uint64_t batch = 0;
    std::uint32_t token = 0;
    std::uint32_t element = 0;
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
};

void Watch(std::uint64_t begin, std::uint64_t end, Kind kind, const Watcher& watcher);

struct Origin {
    const char* kind = nullptr;
    std::uint64_t program = 0;
    std::uint64_t batch = 0;
};

class OriginScope {
public:
    explicit OriginScope(const Origin& origin);
    ~OriginScope();
    OriginScope(const OriginScope&) = delete;
    OriginScope& operator=(const OriginScope&) = delete;

private:
    Origin origin;
    const Origin* previous;
};

Origin CurrentOrigin();

struct Write {
    const char* path = nullptr;
    const char* detail = nullptr;
    const char* origin = nullptr;
    std::uint64_t program = 0;
    std::int64_t element = -1;
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    std::uint64_t batch = 0;
    StoreHistory::Path history = StoreHistory::Path::None;
    std::uint8_t flags = 0;
    std::uint32_t aux = 0;
};

using More = std::function<std::string(const Watcher& watcher)>;
void Report(const Write& write, const More& more = {});
void ReportStore(StoreHistory::Path history, const char* path, const char* detail, std::uint64_t begin, std::uint64_t bytes, const More& more = {}, std::uint8_t flags = StoreHistory::Cpu);
void NoteStore(StoreHistory::Path history, std::uint64_t begin, std::uint64_t bytes, std::uint32_t aux = 0);

std::uint64_t RecorderBatch();
std::string Landing(std::uint64_t watchedBatch);
std::string PacketText();
std::size_t ChangedBytes(std::span<const std::byte> current, std::span<const std::byte> original);
std::string ChangedText(std::uint64_t begin, std::span<const std::byte> current, std::span<const std::byte> original, const Watcher& watcher);

void Stamp(const Watcher& watcher, std::uint64_t address, std::uint64_t bytes, std::span<const std::byte> copied);
void PrintSummary();
std::vector<std::string> Lines();

}

#endif
