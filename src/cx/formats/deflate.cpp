#include "cx/formats/deflate.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <utility>
#include <vector>

namespace cx::deflate {
namespace {

constexpr std::size_t kWindow = 32768;
constexpr std::size_t kMinMatch = 3;
constexpr std::size_t kMaxMatch = 258;
constexpr std::size_t kMaxChain = 128;  // candidates looked at per position
constexpr std::size_t kNiceMatch = 128; // stop searching at a match this long
constexpr std::size_t kHashBits = 15;
constexpr std::size_t kBlockSymbols = 1U << 15U; // symbols per block

constexpr std::array<std::uint16_t, 29> kLengthBase{3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                                    31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr std::array<std::uint8_t, 29> kLengthExtra{0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                                    2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr std::array<std::uint16_t, 30> kDistBase{1,   2,   3,   4,   5,   7,    9,    13,   17,   25,
                                                  33,  49,  65,  97,  129, 193,  257,  385,  513,  769,
                                                  1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr std::array<std::uint8_t, 30> kDistExtra{0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                                  6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
// The order code length code lengths are sent in.
constexpr std::array<std::uint8_t, 19> kCodeLengthOrder{16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

/// A literal (length == 0) or a match.
struct Symbol {
    std::uint16_t length = 0;    // 0 for a literal
    std::uint16_t value = 0;     // the literal byte, or the distance
};

class BitWriter {
public:
    void bits(std::uint32_t value, unsigned count) {
        buffer_ |= static_cast<std::uint64_t>(value) << filled_;
        filled_ += count;
        while (filled_ >= 8) {
            out_ += static_cast<char>(buffer_ & 0xFFU);
            buffer_ >>= 8U;
            filled_ -= 8;
        }
    }
    /// A Huffman code: sent most significant bit first.
    void code(std::uint32_t code, unsigned length) {
        std::uint32_t reversed = 0;
        for (unsigned i = 0; i < length; ++i) {
            reversed |= ((code >> i) & 1U) << (length - 1 - i);
        }
        bits(reversed, length);
    }
    void align() {
        if (filled_ > 0) {
            bits(0, 8 - filled_);
        }
    }
    void bytes(std::string_view data) {
        align();
        out_ += data;
    }
    std::string finish() {
        align();
        return std::move(out_);
    }

private:
    std::string out_;
    std::uint64_t buffer_ = 0;
    unsigned filled_ = 0;
};

std::size_t length_code(std::size_t length) {
    std::size_t i = kLengthBase.size() - 1;
    while (kLengthBase[i] > length) {
        --i;
    }
    return i;
}

std::size_t dist_code(std::size_t dist) {
    std::size_t i = kDistBase.size() - 1;
    while (kDistBase[i] > dist) {
        --i;
    }
    return i;
}

/// Huffman code lengths for `freq`, at most `limit` bits. Ties are broken by symbol
/// index, so the result is deterministic. If the tree is too deep, frequencies are
/// flattened and the tree is built again.
std::vector<std::uint8_t> code_lengths(std::vector<std::uint32_t> freq, unsigned limit) {
    const std::size_t n = freq.size();
    std::vector<std::uint8_t> lengths(n, 0);
    for (;;) {
        std::vector<std::size_t> used;
        for (std::size_t i = 0; i < n; ++i) {
            if (freq[i] > 0) {
                used.push_back(i);
            }
        }
        std::ranges::fill(lengths, 0);
        if (used.size() == 1) {
            lengths[used[0]] = 1;
            return lengths;
        }
        // Nodes: leaves 0..used.size()-1, then internal nodes. (weight, order) is the sort key.
        struct Node {
            std::uint64_t weight;
            std::size_t order;
            std::size_t parent;
        };
        std::vector<Node> nodes;
        for (std::size_t i = 0; i < used.size(); ++i) {
            nodes.push_back({freq[used[i]], i, SIZE_MAX});
        }
        std::vector<std::size_t> active(used.size());
        std::iota(active.begin(), active.end(), 0);
        const auto less = [&](std::size_t a, std::size_t b) {
            return nodes[a].weight != nodes[b].weight ? nodes[a].weight < nodes[b].weight
                                                      : nodes[a].order < nodes[b].order;
        };
        while (active.size() > 1) {
            std::ranges::sort(active, less);
            const auto a = active[0];
            const auto b = active[1];
            nodes.push_back({nodes[a].weight + nodes[b].weight, nodes.size(), SIZE_MAX});
            nodes[a].parent = nodes.size() - 1;
            nodes[b].parent = nodes.size() - 1;
            active.erase(active.begin(), active.begin() + 2);
            active.push_back(nodes.size() - 1);
        }
        unsigned deepest = 0;
        for (std::size_t i = 0; i < used.size(); ++i) {
            unsigned depth = 0;
            for (auto p = nodes[i].parent; p != SIZE_MAX; p = nodes[p].parent) {
                ++depth;
            }
            lengths[used[i]] = static_cast<std::uint8_t>(depth);
            deepest = std::max(deepest, depth);
        }
        if (deepest <= limit) {
            return lengths;
        }
        for (auto& f : freq) {
            if (f > 0) {
                f = (f >> 1U) | 1U;
            }
        }
    }
}

/// Canonical codes for code lengths (RFC 1951 §3.2.2).
std::vector<std::uint32_t> canonical(const std::vector<std::uint8_t>& lengths) {
    std::array<std::uint32_t, 16> count{};
    for (auto l : lengths) {
        if (l > 0) {
            ++count[l];
        }
    }
    std::array<std::uint32_t, 16> next{};
    std::uint32_t code = 0;
    for (unsigned bits = 1; bits < 16; ++bits) {
        code = (code + count[bits - 1]) << 1U;
        next[bits] = code;
    }
    std::vector<std::uint32_t> codes(lengths.size(), 0);
    for (std::size_t i = 0; i < lengths.size(); ++i) {
        if (lengths[i] > 0) {
            codes[i] = next[lengths[i]]++;
        }
    }
    return codes;
}

struct Codes {
    std::vector<std::uint8_t> lit_lengths;
    std::vector<std::uint8_t> dist_lengths;
};

Codes fixed_codes() {
    Codes c;
    c.lit_lengths.assign(288, 8);
    std::fill(c.lit_lengths.begin() + 144, c.lit_lengths.begin() + 256, 9);
    std::fill(c.lit_lengths.begin() + 256, c.lit_lengths.begin() + 280, 7);
    c.dist_lengths.assign(30, 5);
    return c;
}

/// The code length sequence of a dynamic header, run-length encoded with 16/17/18.
struct LengthSymbol {
    std::uint8_t symbol;
    std::uint8_t extra; // the repeat count's extra bits
};

std::vector<LengthSymbol> rle(const std::vector<std::uint8_t>& lengths) {
    std::vector<LengthSymbol> out;
    for (std::size_t i = 0; i < lengths.size();) {
        const auto l = lengths[i];
        std::size_t run = 1;
        while (i + run < lengths.size() && lengths[i + run] == l) {
            ++run;
        }
        std::size_t left = run;
        if (l == 0) {
            while (left >= 11) {
                const auto n = std::min<std::size_t>(left, 138);
                out.push_back({18, static_cast<std::uint8_t>(n - 11)});
                left -= n;
            }
            if (left >= 3) {
                out.push_back({17, static_cast<std::uint8_t>(left - 3)});
                left = 0;
            }
        } else {
            out.push_back({l, 0});
            --left;
            while (left >= 3) {
                const auto n = std::min<std::size_t>(left, 6);
                out.push_back({16, static_cast<std::uint8_t>(n - 3)});
                left -= n;
            }
        }
        for (; left > 0; --left) {
            out.push_back({l, 0});
        }
        i += run;
    }
    return out;
}

unsigned extra_bits_of_length_symbol(std::uint8_t symbol) {
    return symbol == 16 ? 2 : symbol == 17 ? 3 : symbol == 18 ? 7 : 0;
}

/// Writes one block's symbols with the given codes (and the end-of-block code).
void write_symbols(BitWriter& w, const std::vector<Symbol>& symbols, const Codes& c) {
    const auto lit_codes = canonical(c.lit_lengths);
    const auto dist_codes = canonical(c.dist_lengths);
    for (const auto& s : symbols) {
        if (s.length == 0) {
            w.code(lit_codes[s.value], c.lit_lengths[s.value]);
            continue;
        }
        const auto lc = length_code(s.length);
        w.code(lit_codes[257 + lc], c.lit_lengths[257 + lc]);
        w.bits(static_cast<std::uint32_t>(s.length - kLengthBase[lc]), kLengthExtra[lc]);
        const auto dc = dist_code(s.value);
        w.code(dist_codes[dc], c.dist_lengths[dc]);
        w.bits(static_cast<std::uint32_t>(s.value - kDistBase[dc]), kDistExtra[dc]);
    }
    w.code(lit_codes[256], c.lit_lengths[256]);
}

/// Bits the symbols take with these codes (without the end-of-block code).
std::uint64_t symbol_bits(const std::vector<Symbol>& symbols, const Codes& c) {
    std::uint64_t bits = c.lit_lengths[256];
    for (const auto& s : symbols) {
        if (s.length == 0) {
            bits += c.lit_lengths[s.value];
            continue;
        }
        const auto lc = length_code(s.length);
        const auto dc = dist_code(s.value);
        bits += c.lit_lengths[257 + lc] + kLengthExtra[lc] + c.dist_lengths[dc] + kDistExtra[dc];
    }
    return bits;
}

struct DynamicHeader {
    Codes codes;
    std::vector<LengthSymbol> sequence;
    std::vector<std::uint8_t> cl_lengths; // code length code lengths, by symbol
    std::size_t hlit = 0;
    std::size_t hdist = 0;
    std::size_t hclen = 0;

    [[nodiscard]] std::uint64_t bits() const {
        std::uint64_t total = 5 + 5 + 4 + 3 * hclen;
        for (const auto& s : sequence) {
            total += cl_lengths[s.symbol] + extra_bits_of_length_symbol(s.symbol);
        }
        return total;
    }
};

DynamicHeader dynamic_header(const std::vector<Symbol>& symbols) {
    std::vector<std::uint32_t> lit_freq(286, 0);
    std::vector<std::uint32_t> dist_freq(30, 0);
    for (const auto& s : symbols) {
        if (s.length == 0) {
            ++lit_freq[s.value];
        } else {
            ++lit_freq[257 + length_code(s.length)];
            ++dist_freq[dist_code(s.value)];
        }
    }
    lit_freq[256] = 1;
    // Some decoders dislike trees with a single code: make sure each has two.
    if (std::ranges::count_if(lit_freq, [](auto f) { return f > 0; }) < 2) {
        lit_freq[0] = std::max(lit_freq[0], 1U);
    }
    for (std::size_t i = 0; std::ranges::count_if(dist_freq, [](auto f) { return f > 0; }) < 2; ++i) {
        dist_freq[i] = std::max(dist_freq[i], 1U);
    }
    DynamicHeader h;
    h.codes.lit_lengths = code_lengths(lit_freq, 15);
    h.codes.dist_lengths = code_lengths(dist_freq, 15);
    h.hlit = 286;
    while (h.hlit > 257 && h.codes.lit_lengths[h.hlit - 1] == 0) {
        --h.hlit;
    }
    h.hdist = 30;
    while (h.hdist > 1 && h.codes.dist_lengths[h.hdist - 1] == 0) {
        --h.hdist;
    }
    std::vector<std::uint8_t> all(h.codes.lit_lengths.begin(),
                                  h.codes.lit_lengths.begin() + static_cast<std::ptrdiff_t>(h.hlit));
    all.insert(all.end(), h.codes.dist_lengths.begin(), h.codes.dist_lengths.begin() + static_cast<std::ptrdiff_t>(h.hdist));
    h.sequence = rle(all);
    std::vector<std::uint32_t> cl_freq(19, 0);
    for (const auto& s : h.sequence) {
        ++cl_freq[s.symbol];
    }
    if (std::ranges::count_if(cl_freq, [](auto f) { return f > 0; }) < 2) {
        cl_freq[cl_freq[0] > 0 ? 1 : 0] = 1;
    }
    h.cl_lengths = code_lengths(cl_freq, 7);
    h.hclen = 19;
    while (h.hclen > 4 && h.cl_lengths[kCodeLengthOrder[h.hclen - 1]] == 0) {
        --h.hclen;
    }
    return h;
}

void write_dynamic_header(BitWriter& w, const DynamicHeader& h) {
    w.bits(static_cast<std::uint32_t>(h.hlit - 257), 5);
    w.bits(static_cast<std::uint32_t>(h.hdist - 1), 5);
    w.bits(static_cast<std::uint32_t>(h.hclen - 4), 4);
    for (std::size_t i = 0; i < h.hclen; ++i) {
        w.bits(h.cl_lengths[kCodeLengthOrder[i]], 3);
    }
    const auto cl_codes = canonical(h.cl_lengths);
    for (const auto& s : h.sequence) {
        w.code(cl_codes[s.symbol], h.cl_lengths[s.symbol]);
        w.bits(s.extra, extra_bits_of_length_symbol(s.symbol));
    }
}

/// LZ77: the input as literals and back-references, greedy, with hash chains.
std::vector<Symbol> lz77(std::string_view data) {
    std::vector<Symbol> out;
    out.reserve(data.size() / 2 + 16);
    const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(data[i]); };
    const auto hash = [&](std::size_t i) {
        const std::uint32_t v = (static_cast<std::uint32_t>(byte(i)) << 16U) |
                                (static_cast<std::uint32_t>(byte(i + 1)) << 8U) | byte(i + 2);
        return static_cast<std::size_t>((v * 2654435761U) >> (32U - kHashBits));
    };
    std::vector<std::int64_t> head(std::size_t{1} << kHashBits, -1);
    std::vector<std::int64_t> prev(kWindow, -1);
    const auto insert = [&](std::size_t i) {
        if (i + kMinMatch <= data.size()) {
            const auto h = hash(i);
            prev[i % kWindow] = head[h];
            head[h] = static_cast<std::int64_t>(i);
        }
    };
    std::size_t i = 0;
    while (i < data.size()) {
        std::size_t best_len = 0;
        std::size_t best_dist = 0;
        if (i + kMinMatch <= data.size()) {
            const auto limit = std::min(kMaxMatch, data.size() - i);
            auto candidate = head[hash(i)];
            for (std::size_t chain = 0; candidate >= 0 && chain < kMaxChain; ++chain) {
                const auto c = static_cast<std::size_t>(candidate);
                const auto dist = i - c;
                if (dist > kWindow) {
                    break;
                }
                std::size_t len = 0;
                while (len < limit && data[c + len] == data[i + len]) {
                    ++len;
                }
                if (len > best_len) {
                    best_len = len;
                    best_dist = dist;
                    if (len >= kNiceMatch) {
                        break;
                    }
                }
                const auto next = prev[c % kWindow];
                if (next >= candidate) {
                    break; // the slot was reused by a newer position
                }
                candidate = next;
            }
        }
        if (best_len >= kMinMatch) {
            out.push_back({static_cast<std::uint16_t>(best_len), static_cast<std::uint16_t>(best_dist)});
            for (std::size_t k = 0; k < best_len; ++k) {
                insert(i + k);
            }
            i += best_len;
        } else {
            out.push_back({0, byte(i)});
            insert(i);
            ++i;
        }
    }
    return out;
}

} // namespace

std::string compress(std::string_view data) {
    BitWriter w;
    const auto symbols = lz77(data);
    if (symbols.empty()) {
        w.bits(1, 1); // BFINAL
        w.bits(1, 2); // fixed Huffman
        const auto fixed = fixed_codes();
        write_symbols(w, {}, fixed);
        return w.finish();
    }
    std::size_t consumed = 0; // input bytes covered by the blocks so far
    for (std::size_t start = 0; start < symbols.size(); start += kBlockSymbols) {
        const auto end = std::min(symbols.size(), start + kBlockSymbols);
        const std::vector<Symbol> block(symbols.begin() + static_cast<std::ptrdiff_t>(start),
                                        symbols.begin() + static_cast<std::ptrdiff_t>(end));
        std::size_t raw = 0;
        for (const auto& s : block) {
            raw += s.length == 0 ? 1 : s.length;
        }
        const bool last = end == symbols.size();
        const auto fixed = fixed_codes();
        const auto header = dynamic_header(block);
        const auto fixed_bits = symbol_bits(block, fixed);
        const auto dynamic_bits = header.bits() + symbol_bits(block, header.codes);
        // Stored blocks hold at most 65535 bytes each, with 5 bytes of overhead.
        const auto stored_bits = (raw + 5 * ((raw + 65534) / 65535 + 1)) * 8;
        if (stored_bits < fixed_bits && stored_bits < dynamic_bits) {
            const auto bytes = data.substr(consumed, raw);
            for (std::size_t pos = 0; pos < bytes.size() || pos == 0; pos += 65535) {
                const auto len = std::min<std::size_t>(65535, bytes.size() - pos);
                const bool final_piece = last && pos + len >= bytes.size();
                w.bits(final_piece ? 1 : 0, 1);
                w.bits(0, 2);
                w.align();
                const auto n = static_cast<std::uint16_t>(len);
                const auto nn = static_cast<std::uint16_t>(~n);
                w.bits(n, 16);
                w.bits(nn, 16);
                w.bytes(bytes.substr(pos, len));
                if (bytes.empty()) {
                    break;
                }
            }
        } else if (fixed_bits <= dynamic_bits) {
            w.bits(last ? 1 : 0, 1);
            w.bits(1, 2);
            write_symbols(w, block, fixed);
        } else {
            w.bits(last ? 1 : 0, 1);
            w.bits(2, 2);
            write_dynamic_header(w, header);
            write_symbols(w, block, header.codes);
        }
        consumed += raw;
    }
    return w.finish();
}

} // namespace cx::deflate
