#include "src/audio/audio.hpp"
#include "src/audio/stream.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>
#include <windows.h>
#include "windows_decoder.hpp"

namespace fs = std::filesystem;
using namespace voice;

static void require(bool pass, const char* message) {
    if (!pass)
        throw std::runtime_error(message);
}
template <class F> static void rejects(F action, const char* message) {
    try {
        action();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error(message);
}
static int16_t signal(int64_t index) {
    return static_cast<int16_t>((index * 151 % 65003) - 32500);
}
static void addSignal(ChunkWriter& writer, int64_t first, size_t count) {
    std::vector<int16_t> block(2159);
    while (count) {
        size_t n = std::min(block.size(), count);
        for (size_t i = 0; i < n; ++i)
            block[i] = signal(first++);
        writer.append({block.data(), n});
        count -= n;
    }
}
static void checkWave(const fs::path& wav, int64_t first, int64_t end) {
    std::ifstream input(wav, std::ios::binary);
    std::array<char, 44> header{};
    input.read(header.data(), header.size());
    require(std::memcmp(header.data(), "RIFF", 4) == 0 &&
                std::memcmp(header.data() + 36, "data", 4) == 0,
            "missing WAV header");
    require(fs::file_size(wav) == 44 + 2 * static_cast<uint64_t>(end - first), "wrong half-open range");
    std::array<int16_t, 4096> block{};
    while (first < end) {
        size_t n = static_cast<size_t>(std::min<int64_t>(end - first, block.size()));
        input.read(reinterpret_cast<char*>(block.data()), n * 2);
        for (size_t i = 0; i < n; ++i)
            require(block[i] == signal(first++), "sample mismatch");
    }
}
static std::vector<fs::path> chunks(const fs::path& dir) {
    std::vector<fs::path> result;
    for (auto& e : fs::directory_iterator(dir))
        if (e.path().extension() == ".flac")
            result.push_back(e.path());
    std::sort(result.begin(), result.end());
    return result;
}
static void resampling() {
    for (int rate : {44100, 48000, 16000, 8000}) {
        for (int channels : {1, 2}) {
            StreamFormat format{static_cast<uint32_t>(rate), static_cast<uint16_t>(channels),
                                SampleType::float32};
            Normalizer partitioned(format), whole(format);
            std::vector<float> data(rate * channels);
            for (int i = 0; i < rate; ++i) {
                for (int c = 0; c < channels; ++c)
                    data[i * channels + c] = float((i % 97) - 48 + c) / 128;
            }
            auto reference = whole.convert(data.data(), rate, false);
            std::vector<int16_t> combined;
            for (int i = 0; i < rate;) {
                int frames = std::min(113, rate - i);
                auto piece = partitioned.convert(data.data() + i * channels, frames, false);
                combined.insert(combined.end(), piece.begin(), piece.end());
                i += frames;
            }
            require(reference.size() == 16000 && reference == combined, "resampling boundary drift");
            auto zeros = partitioned.convert(nullptr, rate, true);
            require(zeros.size() == 16000 &&
                        std::all_of(zeros.begin(), zeros.end(), [](auto x) { return x == 0; }),
                    "silent packet");
        }
    }
    const int16_t stereo[]{32767, -32767, 1000, 2000, -3000, -1000};
    Normalizer mix({16000, 2, SampleType::pcm16});
    require(mix.convert(stereo, 3, false) == std::vector<int16_t>({0, 1500, -2000}), "downmix");
}
static void timeline(const fs::path& root) {
    auto dir = root / "recording";
    ChunkWriter writer(dir);
    addSignal(writer, 0, 960123);
    require(writer.seal() == 960123, "first marker");
    addSignal(writer, 960123, 723);
    require(readableSamples(dir) == 960123, "unsealed tail visible");
    renderWave(dir, 959997, 960007, root / "clip.wav");
    checkWave(root / "clip.wav", 959997, 960007);
    require(writer.seal() == 960846 && writer.seal() == 960846, "repeated marker");
    renderWave(dir, 960120, 960130, root / "clip.wav");
    checkWave(root / "clip.wav", 960120, 960130);
    rejects([&] { renderWave(dir, 12, 12, root / "clip.wav"); }, "empty range accepted");
    rejects([&] { renderWave(dir, 12, 960847, root / "clip.wav"); }, "unavailable range accepted");
    checkWave(root / "clip.wav", 960120, 960130);
    rejects([&] { ChunkWriter reuse(dir); }, "existing recording overwritten");
    auto files = chunks(dir);
    require(files.size() >= 3, "chunk rollover");
    HANDLE unrelated = CreateFileW(files.front().c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
    require(unrelated != INVALID_HANDLE_VALUE, "could not isolate the beginning of the recording");
    try {
        renderWave(dir, 960120, 960130, root / "clip.wav");
    } catch (...) {
        CloseHandle(unrelated);
        throw std::runtime_error("late clip decoded unrelated earlier audio");
    }
    CloseHandle(unrelated);
    checkWave(root / "clip.wav", 960120, 960130);
    std::stop_source cancel;
    cancel.request_stop();
    rejects([&] { renderWave(dir, 0, 960846, root / "clip.wav", cancel.get_token()); },
            "cancelled audio preparation still completed");
    checkWave(root / "clip.wav", 960120, 960130);
    auto last = files.back();
    auto damaged = root / "damaged";
    fs::copy(dir, damaged, fs::copy_options::recursive);
    fs::resize_file(damaged / last.filename(), fs::file_size(last) - 1);
    require(readableSamples(damaged) == 960123 && readableSamples(damaged) == 960123,
            "damaged tail recovered past prefix");
    auto alien = root / "alien";
    ChunkWriter foreign(alien);
    addSignal(foreign, 0, 51);
    foreign.seal();
    auto replaced = damaged / files.front().filename();
    require(fs::remove(replaced), "remove target in foreign-chunk fixture");
    fs::copy_file(chunks(alien).front(), replaced);
    require(readableSamples(damaged) == 0, "foreign recording accepted");
    fs::remove(files.front());
    require(readableSamples(dir) == 0, "crossed missing chunk");
}
static void crash(const fs::path& root) {
    auto dir = root / "crash";
    {
        ChunkWriter writer(dir);
        addSignal(writer, 0, 5002);
        writer.seal();
        addSignal(writer, 5002, 11);
    }
    std::ofstream(dir / "orphan.part") << "incomplete data";
    require(readableSamples(dir) == 5002, "uncommitted tail exposed");
    auto files = chunks(dir);
    std::fstream file(files.front(), std::ios::binary | std::ios::in | std::ios::out);
    file.seekg(-5, std::ios::end);
    char b = 0;
    file.read(&b, 1);
    b ^= 1;
    file.seekp(-5, std::ios::end);
    file.write(&b, 1);
    file.close();
    require(readableSamples(dir) == 0, "CRC corruption ignored");
}
static void recoveryWhileLocked(const fs::path& root) {
    const auto dir = root / "locked";
    ChunkWriter writer(dir);
    addSignal(writer, 0, 200);
    writer.seal();
    addSignal(writer, 200, 300);
    writer.seal();
    const auto files = chunks(dir);
    require(files.size() == 2, "locked fixture needs two published chunks");
    for (const auto& file : {dir / "recording.id", files.back()}) {
        HANDLE held = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        require(held != INVALID_HANDLE_VALUE, "unable to hold exclusive fixture handle");
        bool reportedSharingViolation = false;
        try {
            (void)readableSamples(dir);
        } catch (const std::system_error& error) {
            reportedSharingViolation = error.code().value() == ERROR_SHARING_VIOLATION;
        }
        CloseHandle(held);
        require(reportedSharingViolation, "recovery treated locked audio as a committed endpoint");
        require(readableSamples(dir) == 500, "retry lost valid audio after releasing the lock");
    }
    fs::rename(dir / "recording.id", dir / "saved.id");
    rejects([&] { readableSamples(dir); }, "missing identity discarded existing published audio");
    std::ofstream(dir / "recording.id", std::ios::binary) << "invalid";
    rejects([&] { readableSamples(dir); }, "unusable identity discarded existing published audio");
    require(readableSamples(root / "never-started") == 0,
            "interrupted startup before capture was not empty");
    rejects([&] { readableSamples(root / "missing-audio-root" / "session"); },
            "missing audio root discarded the recording");
}
static void interoperability(const fs::path& root) {
    auto dir = root / "windows";
    ChunkWriter writer(dir);
    std::vector<int16_t> reference(16397);
    for (size_t i = 4096; i < 8192; ++i)
        reference[i] = static_cast<int16_t>(i - 5000);
    uint32_t seed = 0;
    for (size_t i = 8192; i < reference.size(); ++i) {
        seed = seed * 1664525u + 1013904223u;
        reference[i] = static_cast<int16_t>(seed >> 16);
    }
    writer.append(reference);
    writer.seal();
    auto actual = decoder_test::decode(chunks(dir).front());
    require(actual == reference, "Windows independently decoded different PCM");
}
static void busyMic(const fs::path& root) {
    HANDLE held = CreateMutexW(nullptr, FALSE, L"Local\\VoiceAnnotations-WASAPI-Capture-ae459b15");
    require(held && WaitForSingleObject(held, 0) == WAIT_OBJECT_0,
            "acquire synthetic microphone ownership");
    struct Release {
        HANDLE h;
        ~Release() {
            ReleaseMutex(h);
            CloseHandle(h);
        }
    } release{held};
    Recorder blocked;
    rejects([&] { blocked.start(root / "busy"); }, "concurrent microphone owner accepted");
    require(blocked.position() == 0 && !blocked.error().empty() && !fs::exists(root / "busy"),
            "failed open created audio");
    rejects([&] { blocked.startCompatible(root / "busy"); },
            "compatibility input bypassed microphone owner");
    require(!fs::exists(root / "busy"), "compatibility input created audio while busy");
}
// Invoke explicitly at an interactive desktop. The probe stores ≤ a few seconds
// locally under a fresh temp directory, deletes them on exit, and never exports.
static void liveMic(const fs::path& root, bool compatible = false) {
    auto dir = root / "microphone";
    struct Cleanup {
        fs::path dir;
        ~Cleanup() {
            std::error_code error;
            fs::remove_all(dir, error);
        }
    } cleanup{dir};
    Recorder recording;
    auto before = std::chrono::steady_clock::now();
    if (compatible)
        recording.startCompatible(dir);
    else
        recording.start(dir);
    while (recording.position() < 1600 && recording.error().empty() &&
           std::chrono::steady_clock::now() < before + std::chrono::milliseconds(850))
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    auto first = recording.mark();
    std::this_thread::sleep_until(before + std::chrono::milliseconds(1900));
    int64_t last = 0;
    try {
        last = recording.stop();
    } catch (...) {
        std::cout << "Local microphone: closed marker " << first << ", recoverable prefix "
                  << readableSamples(dir) << " samples\n";
        throw;
    }
    require(first > 0 && last > first && last == readableSamples(dir) && recording.stop() == last,
            "live marker or final commit");
    require(last <= 32000, "two-second microphone sample limit");
    std::cout << "PASS local " << (compatible ? "waveIn" : "WASAPI") << " capture: marker " << first
              << ", total " << last << " samples\n";
}
static void hour(const fs::path& root) {
    auto dir = root / "hour";
    const int64_t n = 16000 * 3600;
    ChunkWriter writer(dir);
    addSignal(writer, 0, n);
    require(writer.seal() == n && readableSamples(dir) == n, "one hour sample clock");
    renderWave(dir, 0, n, root / "hour.wav");
    checkWave(root / "hour.wav", 0, n);
    require(chunks(dir).size() >= 60, "unbounded audio chunk");
}
int main(int argc, char** argv) {
    auto root = fs::temp_directory_path() / ("voice-timeline-" + std::to_string(GetCurrentProcessId()) +
                                             "-" + std::to_string(GetTickCount64()));
    try {
        require(fs::create_directory(root), "test directory collision");
        if (argc == 2 && (std::string(argv[1]) == "--microphone" ||
                          std::string(argv[1]) == "--compatible-microphone")) {
            liveMic(root, std::string(argv[1]) == "--compatible-microphone");
            fs::remove_all(root);
            return 0;
        }
        Recorder idle;
        require(idle.position() == 0 && idle.mark() == 0 && idle.stop() == 0 && idle.error().empty(),
                "idle recorder");
        resampling();
        std::cout << "PASS rate, channel and packet normalization\n";
        busyMic(root);
        std::cout << "PASS busy microphone refuses before starting capture\n";
        timeline(root);
        std::cout << "PASS markers, live range, original-file preservation and gaps\n";
        crash(root);
        std::cout << "PASS restart, orphan writes, foreign chunks and bit corruption\n";
        recoveryWhileLocked(root);
        std::cout << "PASS recovery defers locked identity/chunks and retries the full prefix\n";
        interoperability(root);
        std::cout << "PASS independent Windows Media Foundation FLAC decoding\n";
        for (int i = 1; i < argc; ++i) {
            if (std::string(argv[i]) == "--hour") {
                auto before = std::chrono::steady_clock::now();
                hour(root);
                auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - before)
                              .count();
                std::cout << "PASS hour, verified 57,600,000 individual samples; synthetic fixture, "
                             "encode, decode, full comparison: "
                          << ms << " ms\n";
            } else if (std::string(argv[i]) == "--microphone")
                liveMic(root);
            else if (std::string(argv[i]) == "--compatible-microphone")
                liveMic(root, true);
            else
                throw std::runtime_error("Unknown test argument");
        }
        fs::remove_all(root);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << " test files in " << root << "\n";
        return 1;
    }
}
