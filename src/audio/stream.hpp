#pragma once
#include "audio.hpp"
#include <span>
#include <vector>

namespace voice {
enum class SampleType { pcm8, pcm16, pcm24, pcm32, float32, float64 };
struct StreamFormat {
    std::uint32_t rate;
    std::uint16_t channels;
    SampleType type;
};
class Normalizer {
  public:
    explicit Normalizer(StreamFormat format);
    std::vector<std::int16_t> convert(const void* interleaved, std::size_t frames, bool silent);

  private:
    StreamFormat format_;
    unsigned sampleBytes_;
    std::uint32_t filled_ = 0;
    double sum_ = 0;
};
// Single-writer chunk stream. Its destructor leaves unsealed audio unpublished.
class ChunkWriter {
  public:
    explicit ChunkWriter(const std::filesystem::path& directory);
    ~ChunkWriter();
    ChunkWriter(const ChunkWriter&) = delete;
    ChunkWriter& operator=(const ChunkWriter&) = delete;
    void append(std::span<const std::int16_t> samples);
    std::int64_t seal();

  private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace voice
