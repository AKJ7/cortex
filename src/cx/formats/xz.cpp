/**
 * @file xz.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The xz container (streams, blocks, index) and the LZMA2/LZMA decoder.
 */
#include "cx/formats/xz.hpp"

#include "cx/formats/sha256.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace cx::xz {
namespace {

// The file format is https://tukaani.org/xz/xz-file-format.txt; the LZMA decoder follows
// the structure of xz-embedded (public domain), with its names for the probability arrays.

constexpr std::string_view kMagic{"\xFD"
                                  "7zXZ\0",
                                  6};
constexpr std::string_view kFooterMagic{"YZ"};
constexpr std::uint64_t kLzma2Filter = 0x21;

// --- checks --------------------------------------------------------------------------------

std::array<std::uint32_t, 256> make_crc32_table() {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t n = 0; n < 256; ++n) {
        std::uint32_t c = n;
        for (int k = 0; k < 8; ++k) {
            c = (c & 1U) != 0 ? 0xEDB88320U ^ (c >> 1) : c >> 1;
        }
        table[n] = c;
    }
    return table;
}

std::array<std::uint64_t, 256> make_crc64_table() {
    std::array<std::uint64_t, 256> table{};
    for (std::uint64_t n = 0; n < 256; ++n) {
        std::uint64_t c = n;
        for (int k = 0; k < 8; ++k) {
            c = (c & 1U) != 0 ? 0xC96C5795D7870F42ULL ^ (c >> 1) : c >> 1;
        }
        table[n] = c;
    }
    return table;
}

std::uint32_t crc32(std::string_view data, std::uint32_t crc = 0) {
    static const auto table = make_crc32_table();
    std::uint32_t c = ~crc;
    for (unsigned char byte : data) {
        c = table[(c ^ byte) & 0xFFU] ^ (c >> 8);
    }
    return ~c;
}

std::uint32_t le32(std::string_view data, std::size_t at) {
    std::uint32_t out = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        out |= std::uint32_t{static_cast<unsigned char>(data[at + i])} << (8 * i);
    }
    return out;
}

/// The integrity check of a stream: its type (0 None, 1 CRC32, 4 CRC64, 10 SHA-256) and state.
class Check {
public:
    explicit Check(unsigned type) : type_(type) {}

    static std::optional<std::size_t> size_of(unsigned type) {
        switch (type) {
        case 0: return 0;
        case 1: return 4;
        case 4: return 8;
        case 10: return 32;
        default: return std::nullopt;
        }
    }

    void update(std::string_view data) {
        switch (type_) {
        case 1: crc32_ = crc32(data, crc32_); break;
        case 4: crc64_ = crc64(data, crc64_); break;
        case 10: sha_.update(data); break;
        default: break;
        }
    }

    /// The check as stored after a block (little-endian CRCs, the SHA-256 digest's bytes).
    std::string finish() {
        std::string out;
        if (type_ == 1) {
            for (int i = 0; i < 4; ++i) {
                out += static_cast<char>((crc32_ >> (8 * i)) & 0xFFU);
            }
        } else if (type_ == 4) {
            for (int i = 0; i < 8; ++i) {
                out += static_cast<char>((crc64_ >> (8 * i)) & 0xFFU);
            }
        } else if (type_ == 10) {
            const auto hex = sha_.hex();
            const auto nibble = [](char h) { return h <= '9' ? h - '0' : h - 'a' + 10; };
            for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
                out += static_cast<char>((nibble(hex[i]) << 4) | nibble(hex[i + 1]));
            }
        }
        return out;
    }

private:
    unsigned type_;
    std::uint32_t crc32_ = 0;
    std::uint64_t crc64_ = 0;
    Sha256 sha_;
};

// --- input ---------------------------------------------------------------------------------

/// Pulls bytes from a Source; optionally records them (for the index's CRC-32).
class Input {
public:
    explicit Input(const Source& source) : source_(source) {}

    /// Whether the input is used up (pulling more from the source to find out).
    Result<bool> at_end() {
        if (pos_ < buffer_.size()) {
            return false;
        }
        return fill().transform([](bool more) { return !more; });
    }

    Result<unsigned char> byte() {
        if (pos_ >= buffer_.size()) {
            auto more = fill();
            if (!more) {
                return forward_error(more);
            }
            if (!*more) {
                return fail("the xz data ends early");
            }
        }
        const auto c = static_cast<unsigned char>(buffer_[pos_++]);
        ++consumed_;
        if (record_ != nullptr) {
            *record_ += static_cast<char>(c);
        }
        return c;
    }

    /// Exactly `n` bytes appended to `out`.
    Result<void> read(std::size_t n, std::string& out) {
        while (n > 0) {
            if (pos_ >= buffer_.size()) {
                auto more = fill();
                if (!more) {
                    return forward_error(more);
                }
                if (!*more) {
                    return fail("the xz data ends early");
                }
            }
            const auto take = std::min(n, buffer_.size() - pos_);
            const auto piece = buffer_.substr(pos_, take);
            out += piece;
            if (record_ != nullptr) {
                *record_ += piece;
            }
            pos_ += take;
            consumed_ += take;
            n -= take;
        }
        return {};
    }

    /// An xz variable-length integer (at most 9 bytes, 7 bits each, little-endian).
    Result<std::uint64_t> varint() {
        std::uint64_t value = 0;
        for (int i = 0; i < 9; ++i) {
            auto c = byte();
            if (!c) {
                return forward_error(c);
            }
            value |= std::uint64_t{*c & 0x7FU} << (7 * i);
            if ((*c & 0x80U) == 0) {
                if (i > 0 && *c == 0) {
                    return fail("the xz data is damaged (an integer has a needless zero byte)");
                }
                return value;
            }
        }
        return fail("the xz data is damaged (an integer is too long)");
    }

    [[nodiscard]] std::uint64_t consumed() const { return consumed_; }
    void record(std::string* into) { record_ = into; }

private:
    Result<bool> fill() {
        while (pos_ >= buffer_.size()) {
            if (eof_) {
                return false;
            }
            auto next = source_();
            if (!next) {
                return forward_error(next);
            }
            buffer_ = *next;
            pos_ = 0;
            eof_ = buffer_.empty();
        }
        return true;
    }

    const Source& source_;
    std::string_view buffer_;
    std::size_t pos_ = 0;
    std::uint64_t consumed_ = 0;
    bool eof_ = false;
    std::string* record_ = nullptr;
};

/// Reads a varint from a block header held in memory.
std::optional<std::uint64_t> header_varint(std::string_view data, std::size_t& at) {
    std::uint64_t value = 0;
    for (int i = 0; i < 9 && at < data.size(); ++i) {
        const auto c = static_cast<unsigned char>(data[at++]);
        value |= std::uint64_t{c & 0x7FU} << (7 * i);
        if ((c & 0x80U) == 0) {
            if (i > 0 && c == 0) {
                return std::nullopt;
            }
            return value;
        }
    }
    return std::nullopt;
}

// --- the dictionary ------------------------------------------------------------------------

/// The sliding window: a ring buffer whose new bytes are flushed to the output. Plain
/// fields, because decode_lzma() keeps them in locals while it runs.
struct Dictionary {
    explicit Dictionary(std::size_t size) : buffer(size, 0) {}

    /// Forgets everything (an LZMA2 dictionary reset); the caller flushes first.
    void reset() {
        pos = 0;
        start = 0;
        full = 0;
        total = 0;
    }

    /// Appends a byte; the caller flushes first when at_end().
    void put(unsigned char c) {
        buffer[pos++] = c;
        ++total;
        full = std::min(full + 1, buffer.size());
    }

    /// Whether the write position reached the end of the ring (time to flush).
    [[nodiscard]] bool at_end() const { return pos == buffer.size(); }

    /// The bytes written since the last flush; wraps the ring when it is full.
    std::string_view take() {
        const std::string_view out{reinterpret_cast<const char*>(buffer.data()) + start, pos - start};
        if (pos == buffer.size()) {
            pos = 0;
        }
        start = pos;
        return out;
    }

    std::vector<unsigned char> buffer;
    std::size_t pos = 0;
    std::size_t start = 0;   // the first byte not flushed yet
    std::size_t full = 0;    // how many bytes back are valid
    std::uint64_t total = 0; // bytes since the last reset (for the position-dependent contexts)
};

// --- the range decoder ---------------------------------------------------------------------

constexpr std::uint32_t kTop = 1U << 24;
constexpr int kProbBits = 11;
constexpr std::uint16_t kProbInit = 1U << (kProbBits - 1);
constexpr int kMoveBits = 5;

/// The range decoder's state for one LZMA2 chunk, held in memory.
struct RangeDecoder {
    bool init(std::string_view chunk) {
        data = reinterpret_cast<const unsigned char*>(chunk.data());
        end = data + chunk.size();
        overrun = false;
        range = 0xFFFFFFFFU;
        code = 0;
        if (chunk.size() < 5 || data[0] != 0) {
            return false;
        }
        for (int i = 1; i < 5; ++i) {
            code = (code << 8) | data[i];
        }
        data += 5;
        return true;
    }

    /// Whether the chunk ended exactly: after the last normalization, everything was
    /// read, nothing past it, and the code is 0.
    [[nodiscard]] bool finished() {
        if (range < kTop) {
            range <<= 8;
            if (data < end) {
                code = (code << 8) | *data++;
            } else {
                overrun = true;
            }
        }
        return !overrun && data == end && code == 0;
    }

    const unsigned char* data = nullptr;
    const unsigned char* end = nullptr;
    std::uint32_t range = 0;
    std::uint32_t code = 0;
    bool overrun = false;
};

// --- LZMA ----------------------------------------------------------------------------------

constexpr std::uint32_t kStates = 12;
constexpr std::uint32_t kLitStates = 7;
constexpr std::uint32_t kPosStatesMax = 1U << 4;
constexpr std::uint32_t kMatchLenMin = 2;
constexpr std::uint32_t kLenLowSymbols = 8;
constexpr std::uint32_t kLenMidSymbols = 8;
constexpr std::uint32_t kLenHighSymbols = 256;
constexpr std::uint32_t kDistStates = 4;
constexpr std::uint32_t kDistSlots = 64;
constexpr std::uint32_t kDistModelStart = 4;
constexpr std::uint32_t kDistModelEnd = 14;
constexpr std::uint32_t kFullDistances = 128;
constexpr std::uint32_t kAlignBits = 4;
constexpr std::uint32_t kAlignSize = 1U << kAlignBits;
constexpr std::uint32_t kLiteralCoderSize = 0x300;
constexpr std::uint32_t kLiteralCodersMax = 1U << 4;

struct LenDecoder {
    std::uint16_t choice;
    std::uint16_t choice2;
    std::array<std::array<std::uint16_t, kLenLowSymbols>, kPosStatesMax> low;
    std::array<std::array<std::uint16_t, kLenMidSymbols>, kPosStatesMax> mid;
    std::array<std::uint16_t, kLenHighSymbols> high;
};

/// The LZMA state that persists across LZMA2 chunks until a state reset.
struct Lzma {
    std::uint32_t lc = 0;
    std::uint32_t lp = 0;
    std::uint32_t pb = 0;
    std::uint32_t state = 0;
    std::uint32_t rep0 = 0;
    std::uint32_t rep1 = 0;
    std::uint32_t rep2 = 0;
    std::uint32_t rep3 = 0;
    std::array<std::array<std::uint16_t, kPosStatesMax>, kStates> is_match{};
    std::array<std::uint16_t, kStates> is_rep{};
    std::array<std::uint16_t, kStates> is_rep0{};
    std::array<std::uint16_t, kStates> is_rep1{};
    std::array<std::uint16_t, kStates> is_rep2{};
    std::array<std::array<std::uint16_t, kPosStatesMax>, kStates> is_rep0_long{};
    std::array<std::array<std::uint16_t, kDistSlots>, kDistStates> dist_slot{};
    std::array<std::uint16_t, kFullDistances - kDistModelEnd> dist_special{};
    std::array<std::uint16_t, kAlignSize> dist_align{};
    LenDecoder match_len{};
    LenDecoder rep_len{};
    std::array<std::array<std::uint16_t, kLiteralCoderSize>, kLiteralCodersMax> literal{};

    void reset() {
        state = 0;
        rep0 = rep1 = rep2 = rep3 = 0;
        const auto fill = [](auto& array) {
            auto* first = reinterpret_cast<std::uint16_t*>(&array);
            std::fill_n(first, sizeof(array) / sizeof(std::uint16_t), kProbInit);
        };
        fill(is_match);
        fill(is_rep);
        fill(is_rep0);
        fill(is_rep1);
        fill(is_rep2);
        fill(is_rep0_long);
        fill(dist_slot);
        fill(dist_special);
        fill(dist_align);
        fill(match_len);
        fill(rep_len);
        fill(literal);
    }
};

/// Decodes one LZMA chunk of `size` bytes into the dictionary, flushing with `flush`.
Result<void> decode_lzma(RangeDecoder& rc, Lzma& s, Dictionary& dict, std::size_t size,
                         const std::function<Result<void>()>& flush) {
    // Everything the loop touches lives in locals: the dictionary's bytes may alias any
    // member, so the compiler would otherwise reload them after every byte it writes.
    const unsigned char* in = rc.data;
    const unsigned char* const in_end = rc.end;
    std::uint32_t range = rc.range;
    std::uint32_t code = rc.code;
    bool overrun = rc.overrun;
    unsigned char* const buf = dict.buffer.data();
    const std::size_t dict_size = dict.buffer.size();
    std::size_t pos = dict.pos;
    std::size_t full = dict.full;
    std::uint64_t total = dict.total;
    std::uint32_t state = s.state;
    std::uint32_t rep0 = s.rep0;
    std::uint32_t rep1 = s.rep1;
    std::uint32_t rep2 = s.rep2;
    std::uint32_t rep3 = s.rep3;
    const std::uint32_t lc = s.lc;
    const std::uint32_t pos_mask = (1U << s.pb) - 1;
    const std::uint32_t lit_pos_mask = (1U << s.lp) - 1;

    const auto normalize = [&] {
        if (range < kTop) {
            range <<= 8;
            code <<= 8;
            if (in < in_end) {
                code |= *in++;
            } else {
                overrun = true;
            }
        }
    };
    const auto bit = [&](std::uint16_t& prob) -> std::uint32_t {
        normalize();
        const std::uint32_t bound = (range >> kProbBits) * prob;
        if (code < bound) {
            range = bound;
            prob = static_cast<std::uint16_t>(prob + (((1U << kProbBits) - prob) >> kMoveBits));
            return 0;
        }
        range -= bound;
        code -= bound;
        prob = static_cast<std::uint16_t>(prob - (prob >> kMoveBits));
        return 1;
    };
    // A bit tree of `limit` leaves; the symbol is in [limit, 2 * limit).
    const auto bittree = [&](std::uint16_t* probs, std::uint32_t limit) {
        std::uint32_t symbol = 1;
        do {
            symbol = (symbol << 1) | bit(probs[symbol]);
        } while (symbol < limit);
        return symbol;
    };
    const auto bittree_reverse = [&](std::uint16_t* probs, std::uint32_t& dest, std::uint32_t bits) {
        std::uint32_t symbol = 1;
        for (std::uint32_t i = 0; i < bits; ++i) {
            const auto b = bit(probs[symbol]);
            symbol = (symbol << 1) | b;
            dest += b << i;
        }
    };
    const auto direct = [&](std::uint32_t& dest, std::uint32_t bits) {
        for (std::uint32_t i = 0; i < bits; ++i) {
            normalize();
            range >>= 1;
            std::uint32_t b = 0;
            if (code >= range) {
                code -= range;
                b = 1;
            }
            dest = (dest << 1) | b;
        }
    };
    const auto decode_len = [&](LenDecoder& l, std::uint32_t pos_state) -> std::uint32_t {
        if (bit(l.choice) == 0) {
            return kMatchLenMin + bittree(l.low[pos_state].data(), kLenLowSymbols) - kLenLowSymbols;
        }
        if (bit(l.choice2) == 0) {
            return kMatchLenMin + kLenLowSymbols + bittree(l.mid[pos_state].data(), kLenMidSymbols) - kLenMidSymbols;
        }
        return kMatchLenMin + kLenLowSymbols + kLenMidSymbols + bittree(l.high.data(), kLenHighSymbols) -
               kLenHighSymbols;
    };
    // The byte `distance + 1` back (0 where there is none).
    const auto byte_back = [&](std::uint32_t distance) -> std::uint32_t {
        if (distance >= full) {
            return 0;
        }
        const std::size_t back = std::size_t{distance} + 1;
        return buf[pos >= back ? pos - back : pos + dict_size - back];
    };
    // Copies up to `length` bytes from `rep0 + 1` back (checked by the caller), stopping
    // at the end of the ring; returns how many were copied.
    const auto copy = [&](std::size_t length) {
        const std::size_t back = std::size_t{rep0} + 1;
        std::size_t from = pos >= back ? pos - back : pos + dict_size - back;
        const std::size_t count = std::min(length, dict_size - pos);
        if (from < pos && back >= count) {
            std::memcpy(buf + pos, buf + from, count); // no overlap
        } else if (from < pos) {
            for (std::size_t i = 0; i < count; ++i) {
                buf[pos + i] = buf[from + i]; // a run: each byte copies one just written
            }
        } else {
            for (std::size_t i = 0; i < count; ++i) {
                buf[pos + i] = buf[from];
                if (++from == dict_size) {
                    from = 0;
                }
            }
        }
        pos += count;
        total += count;
        full = std::min(full + count, dict_size);
        return count;
    };

    Result<void> result;
    std::size_t pending = 0; // bytes of a match still to copy after the ring wrapped
    while (size > 0 || pending > 0) {
        if (pos == dict_size) {
            dict.pos = pos;
            dict.full = full;
            dict.total = total;
            result = flush();
            pos = dict.pos;
            if (!result) {
                break;
            }
        }
        if (pending > 0) {
            pending -= copy(pending);
            continue;
        }
        if (overrun) {
            break;
        }
        const auto pos_state = static_cast<std::uint32_t>(total) & pos_mask;
        if (bit(s.is_match[state][pos_state]) == 0) {
            const std::uint32_t prev = byte_back(0);
            const auto index = ((static_cast<std::uint32_t>(total) & lit_pos_mask) << lc) + (prev >> (8 - lc));
            auto* probs = s.literal[index].data();
            std::uint32_t symbol = 1;
            if (state < kLitStates) {
                symbol = bittree(probs, 0x100);
            } else {
                std::uint32_t match_byte = byte_back(rep0) << 1;
                std::uint32_t offset = 0x100;
                do {
                    const std::uint32_t match_bit = match_byte & offset;
                    match_byte <<= 1;
                    const std::uint32_t i = offset + match_bit + symbol;
                    if (bit(probs[i]) != 0) {
                        symbol = (symbol << 1) + 1;
                        offset = match_bit;
                    } else {
                        symbol <<= 1;
                        offset &= ~match_bit;
                    }
                } while (symbol < 0x100);
            }
            buf[pos++] = static_cast<unsigned char>(symbol & 0xFFU);
            ++total;
            if (full < dict_size) {
                ++full;
            }
            state = state <= 3 ? 0 : state <= 9 ? state - 3 : state - 6;
            --size;
            continue;
        }
        std::uint32_t len = 0;
        if (bit(s.is_rep[state]) != 0) {
            if (bit(s.is_rep0[state]) == 0) {
                if (bit(s.is_rep0_long[state][pos_state]) == 0) {
                    state = state < kLitStates ? 9 : 11;
                    len = 1;
                }
            } else {
                std::uint32_t tmp = 0;
                if (bit(s.is_rep1[state]) == 0) {
                    tmp = rep1;
                } else {
                    if (bit(s.is_rep2[state]) == 0) {
                        tmp = rep2;
                    } else {
                        tmp = rep3;
                        rep3 = rep2;
                    }
                    rep2 = rep1;
                }
                rep1 = rep0;
                rep0 = tmp;
            }
            if (len == 0) {
                state = state < kLitStates ? 8 : 11;
                len = decode_len(s.rep_len, pos_state);
            }
        } else {
            state = state < kLitStates ? 7 : 10;
            rep3 = rep2;
            rep2 = rep1;
            rep1 = rep0;
            len = decode_len(s.match_len, pos_state);
            const std::uint32_t dist_state = len < kDistStates + kMatchLenMin ? len - kMatchLenMin : kDistStates - 1;
            const std::uint32_t slot = bittree(s.dist_slot[dist_state].data(), kDistSlots) - kDistSlots;
            if (slot < kDistModelStart) {
                rep0 = slot;
            } else {
                const std::uint32_t bits = (slot >> 1) - 1;
                rep0 = 2 + (slot & 1U);
                if (slot < kDistModelEnd) {
                    rep0 <<= bits;
                    bittree_reverse(s.dist_special.data() + rep0 - slot - 1, rep0, bits);
                } else {
                    direct(rep0, bits - kAlignBits);
                    rep0 <<= kAlignBits;
                    bittree_reverse(s.dist_align.data(), rep0, kAlignBits);
                }
            }
        }
        // LZMA2 chunks have known sizes, so a match never crosses one and there is no end
        // marker; and a distance must point at bytes already there.
        if (len > size || rep0 >= full) {
            overrun = true;
            break;
        }
        size -= len;
        pending = len - copy(len);
    }

    rc.data = in;
    rc.range = range;
    rc.code = code;
    rc.overrun = overrun;
    dict.pos = pos;
    dict.full = full;
    dict.total = total;
    s.state = state;
    s.rep0 = rep0;
    s.rep1 = rep1;
    s.rep2 = rep2;
    s.rep3 = rep3;
    if (!result) {
        return result;
    }
    if (overrun) {
        return fail("the xz data is damaged (invalid LZMA data)");
    }
    return {};
}

// --- LZMA2 and blocks ----------------------------------------------------------------------

/// Decodes one block's LZMA2 data, writing the output through `emit`.
class Lzma2Decoder {
public:
    explicit Lzma2Decoder(std::size_t dict_size) : dict_(dict_size), lzma_(std::make_unique<Lzma>()) {}

    Result<void> run(Input& in, const std::function<Result<void>(std::string_view)>& emit) {
        const auto flush = [&]() -> Result<void> {
            const auto bytes = dict_.take();
            return bytes.empty() ? Result<void>{} : emit(bytes);
        };
        bool need_dict_reset = true;
        bool need_props = true;
        std::string chunk;
        for (;;) {
            auto control = in.byte();
            if (!control) {
                return forward_error(control);
            }
            const unsigned c = *control;
            if (c == 0) {
                return flush();
            }
            if (c >= 0x03 && c < 0x80) {
                return fail("the xz data is damaged (invalid LZMA2 control byte)");
            }
            chunk.clear();
            if (c < 0x80) {
                // An uncompressed chunk (1: with a dictionary reset).
                if (c == 1) {
                    if (auto r = flush(); !r) {
                        return r;
                    }
                    dict_.reset();
                    need_dict_reset = false;
                } else if (need_dict_reset) {
                    return fail("the xz data is damaged (LZMA2 data without a dictionary reset)");
                }
                if (auto r = in.read(2, chunk); !r) {
                    return r;
                }
                const std::size_t size =
                    ((std::size_t{static_cast<unsigned char>(chunk[0])} << 8) | static_cast<unsigned char>(chunk[1])) +
                    1;
                chunk.clear();
                if (auto r = in.read(size, chunk); !r) {
                    return r;
                }
                for (const char ch : chunk) {
                    if (dict_.at_end()) {
                        if (auto r = flush(); !r) {
                            return r;
                        }
                    }
                    dict_.put(static_cast<unsigned char>(ch));
                }
                continue;
            }
            if (auto r = in.read(4, chunk); !r) {
                return r;
            }
            const auto byte_at = [&](std::size_t i) { return std::size_t{static_cast<unsigned char>(chunk[i])}; };
            const std::size_t size = (((c & 0x1FU) << 16) | (byte_at(0) << 8) | byte_at(1)) + 1;
            const std::size_t packed = ((byte_at(2) << 8) | byte_at(3)) + 1;
            if (c >= 0xE0) {
                if (auto r = flush(); !r) {
                    return r;
                }
                dict_.reset();
                need_dict_reset = false;
            } else if (need_dict_reset) {
                return fail("the xz data is damaged (LZMA2 data without a dictionary reset)");
            }
            if (c >= 0xC0) {
                auto props = in.byte();
                if (!props) {
                    return forward_error(props);
                }
                unsigned p = *props;
                if (p >= 9 * 5 * 5) {
                    return fail("the xz data is damaged (invalid LZMA properties)");
                }
                lzma_->lc = p % 9;
                p /= 9;
                lzma_->lp = p % 5;
                lzma_->pb = p / 5;
                if (lzma_->lc + lzma_->lp > 4) {
                    return fail("the xz data uses LZMA properties LZMA2 doesn't allow (lc + lp > 4)");
                }
                need_props = false;
            } else if (need_props) {
                return fail("the xz data is damaged (LZMA2 data without properties)");
            }
            if (c >= 0xA0) {
                lzma_->reset();
            }
            chunk.clear();
            if (auto r = in.read(packed, chunk); !r) {
                return r;
            }
            RangeDecoder rc;
            if (!rc.init(chunk)) {
                return fail("the xz data is damaged (invalid LZMA data)");
            }
            if (auto r = decode_lzma(rc, *lzma_, dict_, size, flush); !r) {
                return r;
            }
            if (!rc.finished()) {
                return fail("the xz data is damaged (an LZMA2 chunk's size doesn't match its data)");
            }
        }
    }

private:
    Dictionary dict_;
    std::unique_ptr<Lzma> lzma_; // 28 KiB of probabilities: not on the stack
};

/// The LZMA2 dictionary size encoded in its one-byte filter property.
std::optional<std::uint64_t> lzma2_dict_size(unsigned bits) {
    if (bits > 40) {
        return std::nullopt;
    }
    if (bits == 40) {
        return 0xFFFFFFFFULL;
    }
    return std::uint64_t{2U | (bits & 1U)} << (bits / 2 + 11);
}

struct IndexRecord {
    std::uint64_t unpadded = 0;
    std::uint64_t uncompressed = 0;
};

/// What a block header says about its data.
struct BlockHeader {
    std::size_t header_size = 0;
    std::uint64_t compressed = UINT64_MAX; // UINT64_MAX: not in the header
    std::uint64_t uncompressed = UINT64_MAX;
    std::size_t capacity = 0; // of the dictionary
};

/// Blocks up to this size are decoded in parallel, at most kMaxQueued bytes of them at once.
constexpr std::uint64_t kMaxParallelBlock = std::uint64_t{256} << 20;
constexpr std::uint64_t kMaxQueued = std::uint64_t{1} << 30;

/// Decodes a block's data, padding and check; `emit` gets the output.
Result<IndexRecord> decode_block(Input& in, const BlockHeader& block, unsigned check_type,
                                 const std::function<Result<void>(std::string_view)>& emit) {
    const auto check_size = *Check::size_of(check_type);
    const auto data_start = in.consumed();
    std::uint64_t output = 0;
    Check check{check_type};
    Lzma2Decoder decoder{block.capacity};
    auto decoded = decoder.run(in, [&](std::string_view bytes) -> Result<void> {
        output += bytes.size();
        if (output > block.uncompressed) {
            return fail("the xz data is damaged (a block is larger than its header says)");
        }
        check.update(bytes);
        return emit(bytes);
    });
    if (!decoded) {
        return forward_error(decoded);
    }
    const auto compressed = in.consumed() - data_start;
    if ((block.compressed != UINT64_MAX && compressed != block.compressed) ||
        (block.uncompressed != UINT64_MAX && output != block.uncompressed)) {
        return fail("the xz data is damaged (a block's size doesn't match its header)");
    }
    for (auto pad = (4 - compressed % 4) % 4; pad > 0; --pad) {
        auto c = in.byte();
        if (!c) {
            return forward_error(c);
        }
        if (*c != 0) {
            return fail("the xz data is damaged (block padding isn't zero)");
        }
    }
    std::string stored;
    if (auto r = in.read(check_size, stored); !r) {
        return forward_error(r);
    }
    if (stored != check.finish()) {
        return fail("the xz data is damaged (a block's check doesn't match)");
    }
    return IndexRecord{.unpadded = block.header_size + compressed + check_size, .uncompressed = output};
}

/// A block decoded on another thread.
struct DecodedBlock {
    IndexRecord record;
    std::string output;
};

/// decode_block() for a block whose data, padding and check are all in `raw`.
Result<DecodedBlock> decode_block_in_memory(std::string_view raw, const BlockHeader& block, unsigned check_type) {
    bool given = false;
    const Source source = [&]() -> Result<std::string_view> {
        if (given) {
            return std::string_view{};
        }
        given = true;
        return raw;
    };
    Input in{source};
    DecodedBlock out;
    out.output.reserve(static_cast<std::size_t>(block.uncompressed));
    auto record = decode_block(in, block, check_type, [&](std::string_view bytes) -> Result<void> {
        out.output += bytes;
        return {};
    });
    if (!record) {
        return forward_error(record);
    }
    if (in.consumed() != raw.size()) {
        return fail("the xz data is damaged (a block's size doesn't match its header)");
    }
    out.record = *record;
    return out;
}

/// Decodes one stream (after its 12-byte header has been read and checked).
Result<void> decode_stream(Input& in, unsigned check_type, std::string_view header_flags, const Sink& sink,
                           const Options& options, std::uint64_t& produced) {
    const auto check_size = *Check::size_of(check_type);
    std::vector<IndexRecord> records;
    const auto workers = std::min<std::size_t>(std::max(1U, std::thread::hardware_concurrency()), 8);
    struct Pending {
        std::future<Result<DecodedBlock>> result;
        std::uint64_t size = 0;
    };
    std::deque<Pending> pending; // blocks being decoded, in file order
    std::uint64_t queued = 0;    // their uncompressed sizes
    // Writes out finished blocks, oldest first, until at most `keep` are left.
    const auto drain = [&](std::size_t keep) -> Result<void> {
        while (pending.size() > keep) {
            auto done = pending.front().result.get();
            queued -= pending.front().size;
            pending.pop_front();
            if (!done) {
                return forward_error(done);
            }
            produced += done->output.size();
            if (produced > options.limit) {
                return fail("the xz data decompresses to more than {} bytes", options.limit);
            }
            records.push_back(done->record);
            if (auto r = sink(done->output); !r) {
                return r;
            }
        }
        return {};
    };
    for (;;) {
        auto first = in.byte();
        if (!first) {
            return forward_error(first);
        }
        if (*first == 0) {
            break; // the index
        }
        // The block header.
        const std::size_t header_size = (std::size_t{*first} + 1) * 4;
        std::string header(1, static_cast<char>(*first));
        if (auto r = in.read(header_size - 1, header); !r) {
            return r;
        }
        if (crc32(std::string_view{header}.substr(0, header_size - 4)) != le32(header, header_size - 4)) {
            return fail("the xz data is damaged (a block header's CRC-32 doesn't match)");
        }
        const auto flags = static_cast<unsigned char>(header[1]);
        if ((flags & 0x3CU) != 0) {
            return fail("the xz data uses block flags cx doesn't know");
        }
        std::size_t at = 2;
        std::uint64_t compressed_size = UINT64_MAX;
        std::uint64_t uncompressed_size = UINT64_MAX;
        if ((flags & 0x40U) != 0) {
            auto v = header_varint(header, at);
            if (!v || *v == 0) {
                return fail("the xz data is damaged (invalid block header)");
            }
            compressed_size = *v;
        }
        if ((flags & 0x80U) != 0) {
            auto v = header_varint(header, at);
            if (!v) {
                return fail("the xz data is damaged (invalid block header)");
            }
            uncompressed_size = *v;
        }
        const unsigned filters = (flags & 0x03U) + 1;
        auto id = header_varint(header, at);
        auto props_size = header_varint(header, at);
        if (!id || !props_size) {
            return fail("the xz data is damaged (invalid block header)");
        }
        if (filters != 1 || *id != kLzma2Filter) {
            return fail("the xz data uses a filter cx doesn't support (only LZMA2 alone is; recompress it with "
                        "`xz` without `--x86`, `--arm64` or `--delta`)");
        }
        if (*props_size != 1 || at >= header_size - 4) {
            return fail("the xz data is damaged (invalid LZMA2 properties)");
        }
        const auto dict_size = lzma2_dict_size(static_cast<unsigned char>(header[at++]));
        if (!dict_size) {
            return fail("the xz data is damaged (invalid LZMA2 dictionary size)");
        }
        for (; at < header_size - 4; ++at) {
            if (header[at] != '\0') {
                return fail("the xz data is damaged (block header padding isn't zero)");
            }
        }
        // A known uncompressed size caps the window: nothing is further back than that.
        auto capacity = *dict_size;
        if (uncompressed_size != UINT64_MAX) {
            capacity = std::min(capacity, std::max<std::uint64_t>(uncompressed_size, 4096));
        }
        if (capacity > options.max_dictionary) {
            return fail("the xz data needs a {} MiB dictionary, more than cx allows ({} MiB)", capacity >> 20,
                        options.max_dictionary >> 20);
        }

        const BlockHeader block{.header_size = header_size,
                                .compressed = compressed_size,
                                .uncompressed = uncompressed_size,
                                .capacity = static_cast<std::size_t>(capacity)};
        // Blocks with both sizes in their headers (what `xz -T` writes, LLVM's archives
        // included) are decoded on several threads and written out in order.
        const bool parallel = workers > 1 && compressed_size != UINT64_MAX && uncompressed_size != UINT64_MAX &&
                              uncompressed_size <= kMaxParallelBlock;
        if (!parallel) {
            if (auto r = drain(0); !r) {
                return r;
            }
            auto record = decode_block(in, block, check_type, [&](std::string_view bytes) -> Result<void> {
                produced += bytes.size();
                if (produced > options.limit) {
                    return fail("the xz data decompresses to more than {} bytes", options.limit);
                }
                return sink(bytes);
            });
            if (!record) {
                return forward_error(record);
            }
            records.push_back(*record);
            continue;
        }
        std::string raw;
        if (auto r = in.read(compressed_size + (4 - compressed_size % 4) % 4 + check_size, raw); !r) {
            return r;
        }
        while (!pending.empty() && (pending.size() >= workers || queued + uncompressed_size > kMaxQueued)) {
            if (auto r = drain(pending.size() - 1); !r) {
                return r;
            }
        }
        queued += uncompressed_size;
        pending.push_back({.result = std::async(std::launch::async,
                                                [block, check_type, raw = std::move(raw)]() -> Result<DecodedBlock> {
                                                    return decode_block_in_memory(raw, block, check_type);
                                                }),
                           .size = uncompressed_size});
    }
    if (auto r = drain(0); !r) {
        return r;
    }

    // The index: its indicator (already read), the records, padding and its CRC-32.
    std::string index{"\0", 1};
    in.record(&index);
    auto count = in.varint();
    if (!count) {
        in.record(nullptr);
        return forward_error(count);
    }
    if (*count != records.size()) {
        in.record(nullptr);
        return fail("the xz data is damaged (its index lists {} blocks, but it has {})", *count, records.size());
    }
    for (const auto& record : records) {
        auto unpadded = in.varint();
        auto uncompressed = unpadded ? in.varint() : Result<std::uint64_t>{0};
        if (!unpadded || !uncompressed) {
            in.record(nullptr);
            return fail("the xz data is damaged (invalid index)");
        }
        if (*unpadded != record.unpadded || *uncompressed != record.uncompressed) {
            in.record(nullptr);
            return fail("the xz data is damaged (its index doesn't match its blocks)");
        }
    }
    while (index.size() % 4 != 0) {
        auto c = in.byte();
        if (!c || *c != 0) {
            in.record(nullptr);
            return fail("the xz data is damaged (invalid index padding)");
        }
    }
    in.record(nullptr);
    std::string crc;
    if (auto r = in.read(4, crc); !r) {
        return r;
    }
    if (crc32(index) != le32(crc, 0)) {
        return fail("the xz data is damaged (the index's CRC-32 doesn't match)");
    }

    // The stream footer.
    std::string footer;
    if (auto r = in.read(12, footer); !r) {
        return r;
    }
    if (footer.substr(10, 2) != kFooterMagic || crc32(std::string_view{footer}.substr(4, 6)) != le32(footer, 0)) {
        return fail("the xz data is damaged (invalid stream footer)");
    }
    if ((std::uint64_t{le32(footer, 4)} + 1) * 4 != index.size() + 4) {
        return fail("the xz data is damaged (the stream footer doesn't match the index)");
    }
    if (footer.substr(8, 2) != header_flags) {
        return fail("the xz data is damaged (the stream footer's flags don't match its header)");
    }
    return {};
}

} // namespace

bool is_xz(std::string_view data) { return data.starts_with(kMagic); }

std::uint64_t crc64(std::string_view data, std::uint64_t crc) {
    static const auto table = make_crc64_table();
    std::uint64_t c = ~crc;
    for (unsigned char byte : data) {
        c = table[(c ^ byte) & 0xFFU] ^ (c >> 8);
    }
    return ~c;
}

Result<void> decode(const Source& source, const Sink& sink, const Options& options) {
    Input in{source};
    std::uint64_t produced = 0;
    bool first = true;
    for (;;) {
        auto end = in.at_end();
        if (!end) {
            return forward_error(end);
        }
        if (*end) {
            return first ? fail("not xz data (it is empty)") : Result<void>{};
        }
        std::string header;
        if (auto r = in.read(4, header); !r) {
            return first ? fail("not xz data") : fail("the xz data is damaged (invalid stream padding)");
        }
        // Stream padding: groups of four zero bytes between and after streams.
        if (!first && header == std::string_view{"\0\0\0\0", 4}) {
            continue;
        }
        if (auto r = in.read(8, header); !r) {
            return first ? fail("not xz data") : r;
        }
        if (!header.starts_with(kMagic)) {
            return first ? fail("not xz data") : fail("the xz data is damaged (there is data after a stream)");
        }
        if (header[6] != '\0' || (static_cast<unsigned char>(header[7]) & 0xF0U) != 0 ||
            crc32(std::string_view{header}.substr(6, 2)) != le32(header, 8)) {
            return fail("the xz data is damaged (invalid stream header)");
        }
        const unsigned check_type = static_cast<unsigned char>(header[7]) & 0x0FU;
        if (!Check::size_of(check_type)) {
            return fail("the xz data uses an integrity check cx doesn't support (type {})", check_type);
        }
        if (auto r = decode_stream(in, check_type, std::string_view{header}.substr(6, 2), sink, options, produced);
            !r) {
            return r;
        }
        first = false;
    }
}

Result<std::string> decompress(std::string_view data, std::uint64_t limit) {
    bool given = false;
    const Source source = [&]() -> Result<std::string_view> {
        if (given) {
            return std::string_view{};
        }
        given = true;
        return data;
    };
    std::string out;
    const Sink sink = [&](std::string_view bytes) -> Result<void> {
        out += bytes;
        return {};
    };
    return decode(source, sink, {.limit = limit, .max_dictionary = std::uint64_t{1} << 30}).transform([&] {
        return std::move(out);
    });
}

} // namespace cx::xz
