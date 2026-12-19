#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <stop_token>
#include <string>

namespace voice {
inline constexpr std::int64_t sampleRate = 16000;

class Recorder {
  public:
    Recorder();
    ~Recorder();
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;
    void start(const std::filesystem::path& recordingDirectory);
    void startCompatible(const std::filesystem::path& recordingDirectory);
    std::int64_t position() const;
    std::string error() const;
    // Returns only after the audio through this sample has been published.
    std::int64_t mark();
    std::int64_t stop();

  private:
    void begin(const std::filesystem::path& recordingDirectory, bool compatible);
    struct State;
    std::unique_ptr<State> state_;
};

// Returns the verified prefix up to a missing or damaged chunk. Access and
// identity failures throw so callers can retry without truncating their notes.
std::int64_t readableSamples(const std::filesystem::path& recordingDirectory);
// Decode only the requested half-open sample interval, one verified chunk at a time.
class ClipReader {
  public:
    ClipReader(const std::filesystem::path& directory, std::int64_t first, std::int64_t end);
    ~ClipReader();
    std::size_t read(std::span<std::int16_t> output);

  private:
    struct State;
    std::unique_ptr<State> state_;
};
void renderWave(const std::filesystem::path& recordingDirectory, std::int64_t start, std::int64_t end,
                const std::filesystem::path& output, std::stop_token cancel = {});
} // namespace voice
