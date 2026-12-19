// The on-disk recording profile is a mono, 16-bit FLAC stream (RFC 9639).
// Each file includes a FLAC APPLICATION block binding it to a recording and offset.
#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

namespace voice::flac {
using Bytes = std::vector<std::uint8_t>;
using Id = std::array<std::uint8_t, 16>;
constexpr unsigned blockSize = 4096;
constexpr unsigned chunkSamples = 8 * 16000;
class InvalidData final : public std::runtime_error {
  public:
    InvalidData() : std::runtime_error("Damaged audio chunk") {}
};
inline void check(bool ok) {
    if (!ok)
        throw InvalidData();
}
inline void put(Bytes& bytes, std::uint64_t v, unsigned count) {
    for (unsigned i = count; i > 0; --i)
        bytes.push_back(static_cast<std::uint8_t>(v >> (8 * (i - 1))));
}
inline std::uint64_t get(std::span<const std::uint8_t> bytes, size_t offset, size_t count) {
    check(offset <= bytes.size() && count <= bytes.size() - offset);
    std::uint64_t v = 0;
    for (size_t i = 0; i < count; ++i)
        v = (v << 8) | bytes[offset + i];
    return v;
}
template <class T, unsigned poly> inline T crc(std::span<const std::uint8_t> bytes) {
    static constexpr auto lookup = [] {
        std::array<T, 256> table{};
        constexpr unsigned shift = 8 * sizeof(T) - 8;
        for (unsigned i = 0; i < 256; ++i) {
            T x = static_cast<T>(i << shift);
            for (int b = 0; b < 8; ++b)
                x = static_cast<T>((x << 1) ^ ((x & (0x80u << shift)) ? poly : 0));
            table[i] = x;
        }
        return table;
    }();
    T value = 0;
    for (auto b : bytes)
        value = static_cast<T>((value << 8) ^ lookup[(value >> (8 * sizeof(T) - 8)) ^ b]);
    return value;
}
struct BitWriter {
    Bytes& out;
    unsigned used = 0;
    void write(unsigned value, unsigned bits) {
        while (bits) {
            if (used == 0)
                out.push_back(0);
            unsigned take = std::min(bits, 8 - used);
            out.back() |= static_cast<std::uint8_t>(((value >> (bits - take)) & ((1u << take) - 1))
                                                    << (8 - used - take));
            used = (used + take) % 8;
            bits -= take;
        }
    }
    void unary(unsigned n) {
        while (n >= 8) {
            write(0, 8);
            n -= 8;
        }
        write(0, n);
        write(1, 1);
    }
};
struct BitReader {
    std::span<const std::uint8_t> bytes;
    size_t bit;
    unsigned read(unsigned bits) {
        unsigned result = 0;
        while (bits) {
            check(bit / 8 < bytes.size());
            unsigned left = 8 - static_cast<unsigned>(bit % 8);
            unsigned take = std::min(bits, left);
            result = (result << take) | ((bytes[bit / 8] >> (left - take)) & ((1u << take) - 1));
            bit += take;
            bits -= take;
        }
        return result;
    }
    unsigned unary(unsigned max) {
        unsigned n = 0;
        while (!read(1)) {
            check(n < max);
            ++n;
        }
        return n;
    }
};
inline unsigned residual(int previous, int current) {
    int diff = current - previous;
    return static_cast<unsigned>(diff >= 0 ? 2 * diff : -2 * diff - 1);
}
inline void frame(Bytes& out, std::span<const std::int16_t> pcm, unsigned index) {
    auto start = out.size();
    put(out, 0xfff87008, 4); // fixed block strategy, explicit 16-bit block size, 16-bit mono
    if (index < 128)
        put(out, index, 1);
    else {
        put(out, 0xc0 | (index >> 6), 1);
        put(out, 0x80 | (index & 63), 1);
    }
    put(out, pcm.size() - 1, 2);
    put(out, crc<std::uint8_t, 0x07>(std::span(out).subspan(start)), 1);
    bool constant = true;
    unsigned long long sum = 0;
    for (size_t i = 1; i < pcm.size(); ++i) {
        sum += residual(pcm[i - 1], pcm[i]);
        if (pcm[i] != pcm[0])
            constant = false;
    }
    if (constant) {
        put(out, 0, 1);
        put(out, static_cast<std::uint16_t>(pcm[0]), 2);
    } else {
        unsigned k = std::min(14u, static_cast<unsigned>(std::bit_width(sum / (pcm.size() - 1))));
        if (k)
            --k;
        size_t riceBits = 26 + (pcm.size() - 1) * (1 + k);
        for (size_t i = 1; i < pcm.size(); ++i)
            riceBits += residual(pcm[i - 1], pcm[i]) >> k;
        if (riceBits < pcm.size() * 16) {
            put(out, 0x12, 1);
            put(out, static_cast<std::uint16_t>(pcm[0]), 2);
            BitWriter b{out};
            b.write(0, 6);
            b.write(k, 4);
            for (size_t i = 1; i < pcm.size(); ++i) {
                unsigned r = residual(pcm[i - 1], pcm[i]);
                b.unary(r >> k);
                b.write(r, k);
            }
        } else {
            put(out, 2, 1);
            for (auto v : pcm)
                put(out, static_cast<std::uint16_t>(v), 2);
        }
    }
    put(out, crc<std::uint16_t, 0x8005>(std::span(out).subspan(start)), 2);
}
inline Bytes encode(const Id& id, std::int64_t first, std::span<const std::int16_t> pcm) {
    check(!pcm.empty() && pcm.size() <= chunkSamples);
    Bytes out;
    out.reserve(pcm.size() * 2 + 256);
    put(out, 0x664c6143, 4);
    put(out, 34, 4); // fLaC, non-final STREAMINFO
    put(out, blockSize, 2);
    put(out, blockSize, 2);
    put(out, 0, 6); // Unknown min/max encoded frame lengths.
    put(out, (std::uint64_t(16000) << 44) | (std::uint64_t(15) << 36) | pcm.size(), 8);
    out.resize(42, 0); // Optional whole-stream MD5 omitted. Every frame has CRC-16.
    put(out, 0x8200001e, 4);
    put(out, 0x76416e6e, 4); // final APPLICATION, vAnn
    out.insert(out.end(), id.begin(), id.end());
    put(out, first, 8);
    put(out, crc<std::uint16_t, 0x8005>(out), 2);
    for (size_t offset = 0; offset < pcm.size(); offset += blockSize)
        frame(out, pcm.subspan(offset, std::min<size_t>(blockSize, pcm.size() - offset)),
              static_cast<unsigned>(offset / blockSize));
    return out;
}
inline size_t headerSamples(std::span<const std::uint8_t> bytes, const Id& id, std::int64_t first) {
    check(bytes.size() >= 76 && get(bytes, 0, 8) == 0x664c614300000022ULL);
    check(get(bytes, 8, 4) == (blockSize * 65536u + blockSize));
    std::uint64_t format = get(bytes, 18, 8);
    check((format >> 36) == ((16000u << 8) | 15));
    size_t total = static_cast<size_t>(format & 0xfffffffffULL);
    check(total > 0 && total <= chunkSamples);
    check(get(bytes, 42, 8) == 0x8200001e76416e6eULL &&
          std::equal(id.begin(), id.end(), bytes.begin() + 50));
    check(get(bytes, 66, 8) == static_cast<std::uint64_t>(first) &&
          get(bytes, 74, 2) == crc<std::uint16_t, 0x8005>(bytes.first(74)));
    return total;
}
inline std::vector<std::int16_t> decode(std::span<const std::uint8_t> bytes, const Id& id,
                                        std::int64_t first) {
    const auto total = headerSamples(bytes, id, first);
    std::vector<std::int16_t> pcm;
    pcm.reserve(total);
    size_t pos = 76;
    for (unsigned index = 0; pcm.size() < total; ++index) {
        size_t start = pos;
        check(get(bytes, pos, 4) == 0xfff87008);
        pos += 4;
        if (index < 128) {
            check(get(bytes, pos, 1) == index);
            ++pos;
        } else {
            check(get(bytes, pos, 2) == ((0xc0 | (index >> 6)) * 256 + (0x80 | (index & 63))));
            pos += 2;
        }
        size_t n = get(bytes, pos, 2) + 1;
        pos += 2;
        check(n == std::min<size_t>(blockSize, total - pcm.size()));
        check(get(bytes, pos, 1) == crc<std::uint8_t, 7>(bytes.subspan(start, pos - start)));
        ++pos;
        auto type = get(bytes, pos, 1);
        ++pos;
        if (type == 0 || type == 2) {
            for (size_t i = 0; i < (type == 0 ? 1 : n); ++i) {
                auto v = static_cast<std::int16_t>(get(bytes, pos, 2));
                pos += 2;
                if (type == 0)
                    pcm.insert(pcm.end(), n, v);
                else
                    pcm.push_back(v);
            }
        } else {
            check(type == 0x12);
            int previous = static_cast<std::int16_t>(get(bytes, pos, 2));
            pos += 2;
            pcm.push_back(static_cast<std::int16_t>(previous));
            BitReader b{bytes, pos * 8};
            check(b.read(6) == 0);
            unsigned k = b.read(4);
            check(k <= 14);
            for (size_t i = 1; i < n; ++i) {
                unsigned quotient = b.unary(131070u >> k);
                unsigned r = (quotient << k) | b.read(k);
                int diff = (r & 1) ? -static_cast<int>((r + 1) / 2) : static_cast<int>(r / 2);
                previous += diff;
                check(previous >= -32768 && previous <= 32767);
                pcm.push_back(static_cast<std::int16_t>(previous));
            }
            if (b.bit % 8)
                check(b.read(8 - static_cast<unsigned>(b.bit % 8)) == 0);
            pos = b.bit / 8;
        }
        check(get(bytes, pos, 2) == crc<std::uint16_t, 0x8005>(bytes.subspan(start, pos - start)));
        pos += 2;
    }
    check(pos == bytes.size());
    return pcm;
}
} // namespace voice::flac
