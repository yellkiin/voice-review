#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "audio.hpp"
#include "stream.hpp"
#include "flac.hpp"
#include <windows.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <mmsystem.h>
#include <ksmedia.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <future>
#include <iomanip>
#include <limits>
#include <mutex>
#include <sstream>
#include <system_error>
#include <thread>
#include <utility>

namespace voice {
namespace fs = std::filesystem;
namespace {
void winCheck(bool ok, const char* action) {
    if (!ok)
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), action);
}
void hrCheck(HRESULT hr, const char* action) {
    if (FAILED(hr))
        throw std::system_error(static_cast<int>(hr), std::system_category(), action);
}
struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    explicit Handle(HANDLE value = INVALID_HANDLE_VALUE) : h(value) {}
    ~Handle() {
        if (h != INVALID_HANDLE_VALUE && h != nullptr)
            CloseHandle(h);
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    void close() {
        if (h != INVALID_HANDLE_VALUE) {
            auto old = std::exchange(h, INVALID_HANDLE_VALUE);
            winCheck(CloseHandle(old), "Close audio file");
        }
    }
};
template <class T> struct Com {
    T* p = nullptr;
    ~Com() {
        if (p)
            p->Release();
    }
    T* operator->() const {
        return p;
    }
    void** out() {
        return reinterpret_cast<void**>(&p);
    }
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
};
flac::Id newId() {
    GUID value{};
    hrCheck(CoCreateGuid(&value), "Create recording identity");
    flac::Id id{};
    std::memcpy(id.data(), &value, sizeof(value));
    return id;
}
std::wstring idString(const flac::Id& id) {
    std::wostringstream s;
    s << std::setfill(L'0') << std::hex;
    for (auto x : id)
        s << std::setw(2) << static_cast<unsigned>(x);
    return s.str();
}
fs::path chunkPath(const fs::path& dir, std::int64_t start) {
    std::wostringstream s;
    s << std::hex << std::setfill(L'0') << std::setw(16) << start << L".flac";
    return dir / s.str();
}
int64_t startingChunk(const fs::path& dir, int64_t sample) {
    if (!sample)
        return 0;
    // Explicit recording marks can seal a short chunk, so offsets are not regular multiples.
    const auto limit = chunkPath(dir, sample).filename().wstring();
    auto nearest = chunkPath(dir, 0).filename().wstring();
    for (const auto& file : fs::directory_iterator(dir)) {
        const auto name = file.path().filename().wstring();
        if (name.size() == 21 && name.ends_with(L".flac") && name > nearest && name <= limit &&
            name.find_first_not_of(L"0123456789abcdef") == 16)
            nearest = name;
    }
    return std::stoll(nearest.substr(0, 16), nullptr, 16);
}
class AtomicFile {
  public:
    explicit AtomicFile(const fs::path& target)
        : target_(target), part_(target.parent_path() / (L"." + idString(newId()) + L".part")),
          file_(CreateFileW(part_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL,
                            nullptr)) {
        winCheck(file_.h != INVALID_HANDLE_VALUE, "Create temporary audio file");
    }
    ~AtomicFile() {
        if (!published_) {
            if (file_.h != INVALID_HANDLE_VALUE)
                CloseHandle(std::exchange(file_.h, INVALID_HANDLE_VALUE));
            DeleteFileW(part_.c_str());
        }
    }
    void write(const void* data, size_t length) {
        if (length > std::numeric_limits<DWORD>::max())
            throw std::runtime_error("Audio write exceeds a Windows packet");
        DWORD written = 0;
        winCheck(WriteFile(file_.h, data, static_cast<DWORD>(length), &written, nullptr), "Write audio");
        if (written != length)
            throw std::runtime_error("Incomplete audio write");
    }
    void finish() {
        winCheck(FlushFileBuffers(file_.h), "Flush audio to disk");
        file_.close();
    }
    const fs::path& path() const {
        return part_;
    }
    void publish(bool replace) {
        winCheck(MoveFileExW(part_.c_str(), target_.c_str(),
                             MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0)),
                 "Publish audio");
        published_ = true;
    }

  private:
    fs::path target_, part_;
    Handle file_;
    bool published_ = false;
};
flac::Bytes readFile(const fs::path& path, size_t limit) {
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr));
    winCheck(file.h != INVALID_HANDLE_VALUE, "Open recorded audio");
    LARGE_INTEGER size{};
    winCheck(GetFileSizeEx(file.h, &size), "Get recorded audio size");
    flac::check(size.QuadPart >= 0 && static_cast<uint64_t>(size.QuadPart) <= limit);
    flac::Bytes bytes(static_cast<size_t>(size.QuadPart));
    if (!bytes.empty()) {
        DWORD received = 0;
        winCheck(ReadFile(file.h, bytes.data(), static_cast<DWORD>(bytes.size()), &received, nullptr),
                 "Read recorded audio");
        if (received != bytes.size())
            throw std::system_error(ERROR_HANDLE_EOF, std::system_category(), "Incomplete audio read");
    }
    return bytes;
}
flac::Id loadId(const fs::path& dir) {
    auto bytes = readFile(dir / L"recording.id", 16);
    flac::check(bytes.size() == 16);
    flac::Id id{};
    std::copy(bytes.begin(), bytes.end(), id.begin());
    return id;
}
std::vector<int16_t> readChunk(const fs::path& path, const flac::Id& id, int64_t first) {
    return flac::decode(readFile(path, flac::chunkSamples * 2 + 4096), id, first);
}
template <class T> T load(const unsigned char* p) {
    T v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}
double amplitude(const unsigned char* p, SampleType type) {
    switch (type) {
    case SampleType::pcm8:
        return (static_cast<int>(*p) - 128) * 256;
    case SampleType::pcm16:
        return load<int16_t>(p);
    case SampleType::pcm24: {
        unsigned u = p[0] | (unsigned(p[1]) << 8) | (unsigned(p[2]) << 16);
        return (static_cast<int>(u ^ 0x800000) - 0x800000) / 256.0;
    }
    case SampleType::pcm32:
        return load<int32_t>(p) / 65536.0;
    case SampleType::float32:
        return load<float>(p) * 32768.0;
    case SampleType::float64:
        return load<double>(p) * 32768.0;
    }
    throw std::runtime_error("Unknown sample representation");
}
} // namespace
Normalizer::Normalizer(StreamFormat f) : format_(f), sampleBytes_(0) {
    if (f.channels < 1 || f.channels > 64 || f.rate < 1000 || f.rate > 768000)
        throw std::runtime_error("Unsupported microphone format");
    switch (f.type) {
    case SampleType::pcm8:
        sampleBytes_ = 1;
        break;
    case SampleType::pcm16:
        sampleBytes_ = 2;
        break;
    case SampleType::pcm24:
        sampleBytes_ = 3;
        break;
    case SampleType::pcm32:
    case SampleType::float32:
        sampleBytes_ = 4;
        break;
    case SampleType::float64:
        sampleBytes_ = 8;
        break;
    }
    if (!sampleBytes_)
        throw std::runtime_error("Unsupported microphone samples");
}
std::vector<int16_t> Normalizer::convert(const void* interleaved, size_t frames, bool silent) {
    if (frames && !silent && !interleaved)
        throw std::runtime_error("Missing microphone samples");
    std::vector<int16_t> out;
    out.reserve((filled_ + frames * sampleRate) / format_.rate);
    auto p = static_cast<const unsigned char*>(interleaved);
    for (size_t i = 0; i < frames; ++i) {
        double x = 0;
        if (!silent) {
            for (unsigned ch = 0; ch < format_.channels; ++ch) {
                auto a = amplitude(p, format_.type);
                p += sampleBytes_;
                if (std::isfinite(a))
                    x += std::clamp(a, -32768.0, 32768.0);
            }
            x /= format_.channels;
        }
        // Integrate each input frame over exact rational output sample periods.
        unsigned remaining = static_cast<unsigned>(sampleRate);
        while (remaining) {
            unsigned n = std::min(remaining, format_.rate - filled_);
            sum_ += x * n;
            filled_ += n;
            remaining -= n;
            if (filled_ == format_.rate) {
                out.push_back(
                    static_cast<int16_t>(std::clamp(std::lround(sum_ / filled_), -32768L, 32767L)));
                sum_ = 0;
                filled_ = 0;
            }
        }
    }
    return out;
}
struct ChunkWriter::State {
    fs::path dir;
    flac::Id id;
    std::vector<int16_t> tail;
    int64_t first = 0;
    explicit State(const fs::path& directory) : dir(directory), id(newId()) {
        fs::create_directories(dir);
        if (!fs::is_empty(dir))
            throw std::runtime_error("Recording directory already contains data");
        AtomicFile identity(dir / L"recording.id");
        identity.write(id.data(), id.size());
        identity.finish();
        identity.publish(false);
        tail.reserve(flac::chunkSamples);
    }
    void seal() {
        if (tail.empty())
            return;
        auto bytes = flac::encode(id, first, tail);
        AtomicFile output(chunkPath(dir, first));
        output.write(bytes.data(), bytes.size());
        output.finish();
        if (readChunk(output.path(), id, first) != tail)
            throw std::runtime_error("Audio validation failed");
        output.publish(false);
        first += tail.size();
        tail.clear();
    }
};
ChunkWriter::ChunkWriter(const fs::path& dir) : state_(std::make_unique<State>(dir)) {}
ChunkWriter::~ChunkWriter() = default;
void ChunkWriter::append(std::span<const int16_t> samples) {
    while (!samples.empty()) {
        size_t n = std::min(samples.size(), flac::chunkSamples - state_->tail.size());
        state_->tail.insert(state_->tail.end(), samples.begin(), samples.begin() + n);
        samples = samples.subspan(n);
        if (state_->tail.size() == flac::chunkSamples)
            state_->seal();
    }
}
int64_t ChunkWriter::seal() {
    state_->seal();
    return state_->first;
}
int64_t readableSamples(const fs::path& dir) {
    flac::Id id;
    try {
        id = loadId(dir);
    } catch (const std::system_error& error) {
        const int code = error.code().value();
        if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND)
            throw;
        // The process may have stopped between creating the DB row and publishing
        // the identity. Existing chunks or a missing audio root need a later retry.
        if (!fs::is_directory(dir.parent_path()))
            throw;
        if (fs::exists(dir)) {
            for (const auto& entry : fs::directory_iterator(dir))
                if (entry.path().extension() == L".flac")
                    throw;
        }
        return 0;
    }
    int64_t position = 0;
    try {
        for (;;)
            position += readChunk(chunkPath(dir, position), id, position).size();
    } catch (const flac::InvalidData&) {
        return position;
    } catch (const std::system_error& error) {
        if (error.code().value() == ERROR_FILE_NOT_FOUND)
            return position;
        throw;
    }
}
struct ClipReader::State {
    fs::path directory;
    flac::Id id;
    int64_t position, end, chunkStart;
    std::vector<int16_t> pcm;
    State(const fs::path& dir, int64_t first, int64_t last)
        : directory(dir), id(loadId(dir)), position(first), end(last),
          chunkStart(startingChunk(dir, first)) {}
};
ClipReader::ClipReader(const fs::path& directory, int64_t first, int64_t end) {
    if (first < 0 || end <= first)
        throw std::runtime_error("录音区间无效");
    state_ = std::make_unique<State>(directory, first, end);
}
ClipReader::~ClipReader() = default;
size_t ClipReader::read(std::span<int16_t> output) {
    auto& s = *state_;
    const auto capacity = output.size();
    while (!output.empty() && s.position < s.end) {
        if (s.position >= s.chunkStart + int64_t(s.pcm.size())) {
            s.chunkStart += int64_t(s.pcm.size());
            s.pcm = readChunk(chunkPath(s.directory, s.chunkStart), s.id, s.chunkStart);
        }
        const auto index = s.position - s.chunkStart;
        if (index >= int64_t(s.pcm.size()))
            throw std::runtime_error("录音片段缺失");
        const auto count =
            std::min({output.size(), s.pcm.size() - size_t(index), size_t(s.end - s.position)});
        std::copy_n(s.pcm.data() + index, count, output.data());
        output = output.subspan(count);
        s.position += int64_t(count);
    }
    return capacity - output.size();
}
void renderWave(const fs::path& dir, int64_t first, int64_t end, const fs::path& output,
                std::stop_token cancel) {
    if (first < 0 || end <= first || end - first > (std::numeric_limits<uint32_t>::max() - 36) / 2)
        throw std::runtime_error("Invalid WAV range or WAV volume exceeds 4 GB");
    if (output.extension() != L".wav" && output.extension() != L".WAV" &&
        fs::weakly_canonical(output.parent_path()) == fs::weakly_canonical(dir))
        throw std::runtime_error("Output would overwrite recording data");
    ClipReader reader(dir, first, end);
    AtomicFile destination(output);
    uint32_t byteCount = static_cast<uint32_t>(end - first) * 2;
    std::array<uint8_t, 44> header{};
    auto put = [&](size_t off, uint32_t value, int n) {
        for (int i = 0; i < n; ++i)
            header[off + i] = static_cast<uint8_t>(value >> (8 * i));
    };
    std::memcpy(header.data(), "RIFF", 4);
    put(4, 36 + byteCount, 4);
    std::memcpy(header.data() + 8, "WAVEfmt ", 8);
    put(16, 16, 4);
    put(20, 1, 2);
    put(22, 1, 2);
    put(24, 16000, 4);
    put(28, 32000, 4);
    put(32, 2, 2);
    put(34, 16, 2);
    std::memcpy(header.data() + 36, "data", 4);
    put(40, byteCount, 4);
    destination.write(header.data(), header.size());
    std::array<int16_t, 16384> samples;
    for (;;) {
        if (cancel.stop_requested())
            throw std::runtime_error("任务已取消");
        auto count = reader.read(samples);
        if (!count)
            break;
        destination.write(samples.data(), count * sizeof(int16_t));
    }
    destination.finish();
    destination.publish(true);
}

namespace {
using Fence = std::shared_ptr<std::promise<int64_t>>;
// Only the capture thread enqueues. A fence follows all previous packets on the
// same queue. Compression, disk flush and read-back never block the WASAPI thread.
class DiskQueue {
    struct Item {
        std::vector<int16_t> pcm;
        Fence fence;
    };
    ChunkWriter writer_;
    std::mutex lock_;
    std::condition_variable wake_;
    std::deque<Item> items_;
    size_t buffered_ = 0;
    bool closing_ = false;
    std::exception_ptr fault_;
    int64_t last_ = 0;
    std::thread thread_;
    void consume() {
        Fence current;
        try {
            for (;;) {
                Item item;
                {
                    std::unique_lock lock(lock_);
                    wake_.wait(lock, [&] { return closing_ || !items_.empty(); });
                    if (items_.empty())
                        break;
                    item = std::move(items_.front());
                    items_.pop_front();
                    buffered_ -= item.pcm.size();
                }
                current = std::move(item.fence);
                if (current) {
                    current->set_value(writer_.seal());
                    current.reset();
                } else
                    writer_.append(item.pcm);
            }
            last_ = writer_.seal();
        } catch (...) {
            std::lock_guard lock(lock_);
            fault_ = std::current_exception();
            if (current)
                current->set_exception(fault_);
            for (auto& item : items_)
                if (item.fence)
                    item.fence->set_exception(fault_);
            items_.clear();
            buffered_ = 0;
        }
    }

  public:
    explicit DiskQueue(const fs::path& dir) : writer_(dir), thread_([this] { consume(); }) {}
    ~DiskQueue() {
        try {
            finish();
        } catch (...) {
        }
    }
    void push(std::vector<int16_t> pcm, Fence fence = {}) {
        std::lock_guard lock(lock_);
        if (fault_)
            std::rethrow_exception(fault_);
        if (buffered_ + pcm.size() > 4 * sampleRate)
            throw std::runtime_error("Disk cannot keep up with microphone");
        buffered_ += pcm.size();
        items_.push_back({std::move(pcm), std::move(fence)});
        wake_.notify_one();
    }
    void check() {
        std::lock_guard lock(lock_);
        if (fault_)
            std::rethrow_exception(fault_);
    }
    int64_t finish() {
        {
            std::lock_guard lock(lock_);
            closing_ = true;
            wake_.notify_one();
        }
        if (thread_.joinable())
            thread_.join();
        check();
        return last_;
    }
};
StreamFormat mixFormat(WAVEFORMATEX* f) {
    bool pcm = f->wFormatTag == WAVE_FORMAT_PCM;
    bool floating = f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE && f->cbSize >= 22) {
        auto ext = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(f);
        constexpr GUID pcmId = {STATIC_KSDATAFORMAT_SUBTYPE_PCM};
        constexpr GUID floatId = {STATIC_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT};
        pcm = IsEqualGUID(ext->SubFormat, pcmId);
        floating = IsEqualGUID(ext->SubFormat, floatId);
    }
    if (f->nBlockAlign != f->nChannels * (f->wBitsPerSample / 8))
        throw std::runtime_error("Invalid microphone block alignment");
    StreamFormat type{f->nSamplesPerSec, f->nChannels, SampleType::pcm16};
    if (pcm && f->wBitsPerSample == 8)
        type.type = SampleType::pcm8;
    else if (pcm && f->wBitsPerSample == 16)
        type.type = SampleType::pcm16;
    else if (pcm && f->wBitsPerSample == 24)
        type.type = SampleType::pcm24;
    else if (pcm && f->wBitsPerSample == 32)
        type.type = SampleType::pcm32;
    else if (floating && f->wBitsPerSample == 32)
        type.type = SampleType::float32;
    else if (floating && f->wBitsPerSample == 64)
        type.type = SampleType::float64;
    else
        throw std::runtime_error("Unsupported microphone mix format");
    return type;
}
struct Apartment {
    Apartment() {
        hrCheck(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "Initialize microphone COM");
    }
    ~Apartment() {
        CoUninitialize();
    }
};
struct MicLease {
    Handle guard{CreateMutexW(nullptr, FALSE, L"Local\\VoiceAnnotations-WASAPI-Capture-ae459b15")};
    MicLease() {
        winCheck(guard.h != nullptr, "Open microphone lock");
        DWORD result = WaitForSingleObject(guard.h, 0);
        if (result == WAIT_TIMEOUT)
            throw std::runtime_error("A voice annotation recording already uses the microphone");
        winCheck(result == WAIT_OBJECT_0 || result == WAIT_ABANDONED, "Acquire microphone lock");
    }
    ~MicLease() {
        ReleaseMutex(guard.h);
    }
};
struct AudioScheduling {
    DWORD task = 0;
    HANDLE profile = AvSetMmThreadCharacteristicsW(L"Audio", &task);
    ~AudioScheduling() {
        if (profile)
            AvRevertMmThreadCharacteristics(profile);
    }
};
class Input {
  public:
    Handle packets{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    Input() {
        winCheck(packets.h != nullptr, "Create microphone event");
    }
    virtual ~Input() = default;
    virtual StreamFormat open() = 0;
    virtual void start() = 0;
    virtual void stop() = 0;
    virtual bool drain(Normalizer&, DiskQueue&, std::atomic<int64_t>&) = 0;
};
class Capture : public Input {
    Com<IMMDeviceEnumerator> enumerator_;
    Com<IMMDevice> device_;
    Com<IAudioClient> client_;
    Com<IAudioCaptureClient> capture_;
    bool running_ = false, seen_ = false, clockKnown_ = false;
    UINT64 nextFrame_ = 0, lastClock_ = 0;
    UINT32 previousSize_ = 0, inputRate_ = 0;

  public:
    StreamFormat open() override {
        hrCheck(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                 __uuidof(IMMDeviceEnumerator), enumerator_.out()),
                "Open Windows audio device list");
        hrCheck(enumerator_->GetDefaultAudioEndpoint(eCapture, eConsole, &device_.p),
                "Select default recording device");
        hrCheck(device_->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client_.out()),
                "Activate microphone");
        WAVEFORMATEX* format = nullptr;
        hrCheck(client_->GetMixFormat(&format), "Read microphone format");
        std::unique_ptr<WAVEFORMATEX, decltype(&CoTaskMemFree)> owned(format, &CoTaskMemFree);
        auto source = mixFormat(format);
        inputRate_ = source.rate;
        hrCheck(client_->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 1000000,
                                    0, format, nullptr),
                "Open WASAPI shared capture (check microphone access)");
        hrCheck(client_->SetEventHandle(packets.h), "Register microphone packet event");
        hrCheck(client_->GetService(__uuidof(IAudioCaptureClient), capture_.out()),
                "Open capture buffer");
        return source;
    }
    void start() override {
        hrCheck(client_->Start(), "Start microphone");
        running_ = true;
    }
    void stop() override {
        if (running_) {
            hrCheck(client_->Stop(), "Stop microphone");
            running_ = false;
        }
    }
    ~Capture() override {
        if (running_)
            client_->Stop();
    }
    bool drain(Normalizer& normalizer, DiskQueue& sink, std::atomic<int64_t>& position) override {
        bool any = false;
        for (;;) {
            UINT32 available = 0;
            hrCheck(capture_->GetNextPacketSize(&available), "Check microphone connection");
            if (!available)
                return any;
            UINT32 frames = 0;
            DWORD flags = 0;
            BYTE* data = nullptr;
            UINT64 first = 0, clock = 0;
            HRESULT result = capture_->GetBuffer(&data, &frames, &flags, &first, &clock);
            hrCheck(result, "Read microphone packet");
            if (result == AUDCLNT_S_BUFFER_EMPTY)
                return any;
            struct Packet {
                IAudioCaptureClient* client;
                UINT32 count;
                bool owned = true;
                ~Packet() {
                    if (owned)
                        client->ReleaseBuffer(count);
                }
                void release() {
                    owned = false;
                    hrCheck(client->ReleaseBuffer(count), "Release microphone buffer");
                }
            } packet{capture_.p, frames};
            bool goodClock = (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) == 0;
            if (seen_ && ((flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) ||
                          (goodClock && clockKnown_ && first != nextFrame_))) {
                const char* reason = (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY)
                                         ? "Device reported a capture gap"
                                         : "Device sample position changed";
                auto clockFrames = std::llround(
                    static_cast<double>(static_cast<int64_t>(clock) - static_cast<int64_t>(lastClock_)) *
                    inputRate_ / 10000000.0);
                throw std::runtime_error(
                    std::string(reason) + " at output sample " + std::to_string(position.load()) +
                    " (expected input " + std::to_string(nextFrame_) + ", received " +
                    std::to_string(first) + ", elapsed input frames by capture timestamps " +
                    std::to_string(clockFrames) + ", previous packet " + std::to_string(previousSize_) +
                    ")");
            }
            auto samples = normalizer.convert(data, frames, (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0);
            packet.release();
            size_t count = samples.size();
            if (count) {
                sink.push(std::move(samples));
                position.fetch_add(static_cast<int64_t>(count));
            }
            seen_ = true;
            clockKnown_ = goodClock;
            nextFrame_ = first + frames;
            lastClock_ = clock;
            previousSize_ = frames;
            any = true;
        }
    }
};
void mmCheck(MMRESULT result, const char* action) {
    if (result == MMSYSERR_NOERROR)
        return;
    throw std::runtime_error(std::string(action) + " (Windows multimedia error " +
                             std::to_string(result) + ")");
}
class WaveInput : public Input {
    static constexpr size_t count = 24;
    static constexpr size_t perBuffer = 320; // 20 ms, 480 ms of queued capacity
    struct Slot {
        std::array<int16_t, perBuffer> pcm{};
        WAVEHDR header{};
    };
    std::array<Slot, count> slots_{};
    size_t next_ = 0, prepared_ = 0;
    HWAVEIN input_ = nullptr;
    bool running_ = false;

  public:
    StreamFormat open() override {
        WAVEFORMATEX format{WAVE_FORMAT_PCM, 1, 16000, 32000, 2, 16, 0};
        mmCheck(waveInOpen(&input_, WAVE_MAPPER, &format, reinterpret_cast<DWORD_PTR>(packets.h), 0,
                           CALLBACK_EVENT),
                "Open Windows compatibility microphone (check the default input and microphone access)");
        for (auto& slot : slots_) {
            slot.header.lpData = reinterpret_cast<char*>(slot.pcm.data());
            slot.header.dwBufferLength = static_cast<DWORD>(slot.pcm.size() * sizeof(int16_t));
            mmCheck(waveInPrepareHeader(input_, &slot.header, sizeof(WAVEHDR)),
                    "Prepare microphone buffer");
            ++prepared_;
            mmCheck(waveInAddBuffer(input_, &slot.header, sizeof(WAVEHDR)), "Queue microphone buffer");
        }
        return {16000, 1, SampleType::pcm16};
    }
    ~WaveInput() override {
        if (!input_)
            return;
        waveInReset(input_);
        for (size_t i = 0; i < prepared_; ++i)
            waveInUnprepareHeader(input_, &slots_[i].header, sizeof(WAVEHDR));
        waveInClose(input_);
    }
    void start() override {
        mmCheck(waveInStart(input_), "Start Windows compatibility microphone");
        running_ = true;
    }
    void stop() override {
        if (running_) {
            mmCheck(waveInStop(input_), "Stop Windows compatibility microphone");
            running_ = false;
        }
    }
    bool drain(Normalizer&, DiskQueue& sink, std::atomic<int64_t>& position) override {
        bool any = false;
        // If even the last pending buffer is done, the driver can no longer
        // accept samples. Preserve the known queued prefix and report the gap.
        bool exhausted = running_ && (slots_[(next_ + count - 1) % count].header.dwFlags & WHDR_DONE);
        if (exhausted)
            stop();
        for (size_t n = 0; n < count; ++n) {
            auto& slot = slots_[next_];
            if (!(slot.header.dwFlags & WHDR_DONE))
                break;
            auto bytes = slot.header.dwBytesRecorded;
            if (bytes > slot.header.dwBufferLength || bytes % 2 ||
                (running_ && bytes != slot.header.dwBufferLength))
                throw std::runtime_error("Windows compatibility input returned an incomplete packet");
            if (bytes) {
                sink.push(std::vector<int16_t>(slot.pcm.begin(), slot.pcm.begin() + bytes / 2));
                position.fetch_add(bytes / 2);
                any = true;
            }
            if (running_) {
                slot.header.dwBytesRecorded = 0;
                mmCheck(waveInAddBuffer(input_, &slot.header, sizeof(WAVEHDR)),
                        "Requeue microphone buffer");
            }
            next_ = (next_ + 1) % count;
        }
        if (exhausted)
            throw std::runtime_error("Windows compatibility microphone ran out of queued buffers");
        return any;
    }
};
} // namespace
struct Recorder::State {
    struct Command {
        Fence reply;
        bool stop = false;
    };
    std::mutex api, lock;
    std::atomic<int64_t> position = 0;
    Handle control{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    std::thread thread;
    Command pending;
    std::exception_ptr failure;
    bool done = true;
    State() {
        winCheck(control.h != nullptr, "Create recording control event");
    }
    void capture(const fs::path& dir, bool compatible, std::promise<void> startup) {
        bool announced = false;
        Command command;
        try {
            Apartment apartment;
            MicLease lease;
            std::unique_ptr<Input> device;
            if (compatible)
                device = std::make_unique<WaveInput>();
            else
                device = std::make_unique<Capture>();
            Normalizer normalizer(device->open());
            DiskQueue sink(dir);
            AudioScheduling priority;
            device->start();
            struct StopOnExit {
                Input& device;
                ~StopOnExit() {
                    try {
                        device.stop();
                    } catch (...) {
                    }
                }
            } cleanup{*device};
            startup.set_value();
            announced = true;
            HANDLE events[] = {control.h, device->packets.h};
            auto lastPacket = GetTickCount64();
            for (;;) {
                DWORD result = WaitForMultipleObjects(2, events, FALSE, 500);
                winCheck(result != WAIT_FAILED, "Wait for microphone packet");
                {
                    std::lock_guard guard(lock);
                    command = std::exchange(pending, {});
                }
                if (command.stop)
                    device->stop();
                sink.check();
                if (device->drain(normalizer, sink, position))
                    lastPacket = GetTickCount64();
                if (command.stop) {
                    position = sink.finish();
                    {
                        std::lock_guard guard(lock);
                        done = true;
                    }
                    command.reply->set_value(position.load());
                    return;
                }
                if (command.reply) {
                    sink.push({}, command.reply);
                    command = {};
                }
                if (GetTickCount64() - lastPacket > 10000)
                    throw std::runtime_error("Microphone stopped delivering samples");
            }
        } catch (...) {
            auto error = std::current_exception();
            {
                std::lock_guard guard(lock);
                done = true;
                failure = error;
                if (pending.reply)
                    pending.reply->set_exception(error);
                pending = {};
            }
            if (command.reply)
                command.reply->set_exception(error);
            if (!announced)
                startup.set_exception(error);
        }
    }
    int64_t issue(bool stopping) {
        Fence reply = std::make_shared<std::promise<int64_t>>();
        auto result = reply->get_future();
        {
            std::lock_guard guard(lock);
            if (failure)
                std::rethrow_exception(failure);
            if (done)
                return position.load();
            pending = {reply, stopping};
        }
        winCheck(SetEvent(control.h), "Notify capture thread");
        return result.get();
    }
};
Recorder::Recorder() : state_(std::make_unique<State>()) {}
Recorder::~Recorder() {
    try {
        stop();
    } catch (...) {
    }
    if (state_->thread.joinable())
        state_->thread.join();
}
void Recorder::start(const fs::path& dir) {
    begin(dir, false);
}
void Recorder::startCompatible(const fs::path& dir) {
    begin(dir, true);
}
void Recorder::begin(const fs::path& dir, bool compatible) {
    auto& s = *state_;
    std::lock_guard api(s.api);
    {
        std::lock_guard lock(s.lock);
        if (!s.done)
            throw std::runtime_error("Recording is already active");
    }
    if (s.thread.joinable())
        s.thread.join();
    std::promise<void> started;
    auto ready = started.get_future();
    {
        std::lock_guard lock(s.lock);
        s.position = 0;
        s.done = false;
        s.failure = nullptr;
        s.pending = {};
    }
    try {
        s.thread = std::thread([&s, dir, compatible, p = std::move(started)]() mutable {
            s.capture(dir, compatible, std::move(p));
        });
        ready.get();
    } catch (...) {
        if (s.thread.joinable())
            s.thread.join();
        std::lock_guard lock(s.lock);
        s.done = true;
        throw;
    }
}
int64_t Recorder::position() const {
    return state_->position.load();
}
std::string Recorder::error() const {
    std::lock_guard lock(state_->lock);
    if (state_->failure) {
        try {
            std::rethrow_exception(state_->failure);
        } catch (const std::exception& e) {
            return e.what();
        }
    }
    return {};
}
int64_t Recorder::mark() {
    std::lock_guard api(state_->api);
    return state_->issue(false);
}
int64_t Recorder::stop() {
    auto& s = *state_;
    std::lock_guard api(s.api);
    try {
        auto position = s.issue(true);
        if (s.thread.joinable())
            s.thread.join();
        return position;
    } catch (...) {
        if (s.thread.joinable())
            s.thread.join();
        throw;
    }
}
} // namespace voice
