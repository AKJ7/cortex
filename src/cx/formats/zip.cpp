#include "cx/formats/zip.hpp"

#include "cx/formats/archive.hpp"
#include "cx/formats/deflate.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/time.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <utility>

namespace cx::zip {

namespace {

// --- inflate (RFC 1951) -----------------------------------------------------

/// LSB-first bit reader. Reading past the end yields zero bits and marks the
/// stream as overrun, which the decoder checks once per symbol.
class Bits {
public:
    explicit Bits(std::string_view data)
        : begin_{reinterpret_cast<const unsigned char*>(data.data())}, p_{begin_}, end_{p_ + data.size()} {}

    std::uint32_t peek(unsigned n) {
        if (count_ < n) {
            refill();
        }
        return static_cast<std::uint32_t>(buffer_ & ((std::uint64_t{1} << n) - 1));
    }
    void drop(unsigned n) {
        buffer_ >>= n;
        count_ -= n;
    }
    std::uint32_t take(unsigned n) {
        if (n == 0) {
            return 0;
        }
        const auto v = peek(n);
        drop(n);
        return v;
    }
    /// Skips to the next byte boundary (before a stored block).
    void align() { drop(count_ % 8); }
    /// Whether bits past the end of the data were consumed.
    [[nodiscard]] bool overrun() const { return padding_ * 8 > count_; }
    /// Bytes consumed so far, counting a partly read byte as consumed.
    [[nodiscard]] std::size_t consumed() const { return static_cast<std::size_t>(p_ - begin_) + padding_ - count_ / 8; }

private:
    void refill() {
        while (count_ <= 56) {
            if (p_ < end_) {
                buffer_ |= std::uint64_t{*p_++} << count_;
            } else {
                ++padding_;
            }
            count_ += 8;
        }
    }

    const unsigned char* begin_;
    const unsigned char* p_;
    const unsigned char* end_;
    std::uint64_t buffer_ = 0;
    unsigned count_ = 0;
    std::size_t padding_ = 0; // zero bytes added after the end
};

constexpr unsigned kMaxBits = 15;

/// A canonical Huffman code. Codes of up to kFastBits bits are looked up in one
/// table step; longer ones are decoded bit by bit from the code-length counts.
class Huffman {
public:
    /// Fails for over-subscribed codes. Incomplete codes are fine (deflate allows
    /// them for distances); their unused codes fail when decoded.
    bool build(std::span<const std::uint8_t> lengths) {
        count_.fill(0);
        fast_.fill(0);
        for (auto len : lengths) {
            ++count_[len];
        }
        count_[0] = 0;
        int left = 1;
        for (unsigned len = 1; len <= kMaxBits; ++len) {
            left = left * 2 - count_[len];
            if (left < 0) {
                return false;
            }
        }
        std::array<std::uint16_t, kMaxBits + 2> offset{};
        for (unsigned len = 1; len <= kMaxBits; ++len) {
            offset[len + 1] = static_cast<std::uint16_t>(offset[len] + count_[len]);
        }
        for (std::size_t sym = 0; sym < lengths.size(); ++sym) {
            if (lengths[sym] != 0) {
                symbol_[offset[lengths[sym]]++] = static_cast<std::uint16_t>(sym);
            }
        }
        // The fast table, indexed by the next kFastBits bits as they come off the stream
        // (deflate sends Huffman codes most significant bit first, hence the reversal).
        unsigned code = 0;
        std::size_t index = 0;
        for (unsigned len = 1; len <= kFastBits; ++len) {
            for (unsigned i = 0; i < count_[len]; ++i, ++code, ++index) {
                unsigned reversed = 0;
                for (unsigned b = 0; b < len; ++b) {
                    reversed |= ((code >> b) & 1U) << (len - 1 - b);
                }
                const auto entry = static_cast<std::uint16_t>((symbol_[index] << 4) | len);
                for (unsigned j = reversed; j < (1U << kFastBits); j += 1U << len) {
                    fast_[j] = entry;
                }
            }
            code <<= 1;
        }
        return true;
    }

    /// The next symbol, or -1 for a code that isn't in the table.
    int decode(Bits& bits) const {
        const auto next = bits.peek(kMaxBits);
        if (const auto entry = fast_[next & ((1U << kFastBits) - 1)]; entry != 0) {
            bits.drop(entry & 15U);
            return entry >> 4;
        }
        // The slow path, as in zlib's puff.c: walk the lengths, one bit at a time.
        int code = 0;
        int first = 0;
        int index = 0;
        for (unsigned len = 1; len <= kMaxBits; ++len) {
            code |= static_cast<int>((next >> (len - 1)) & 1U);
            const int count = count_[len];
            if (code - count < first) {
                bits.drop(len);
                return symbol_[static_cast<std::size_t>(index + (code - first))];
            }
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        return -1;
    }

private:
    static constexpr unsigned kFastBits = 10;
    std::array<std::uint16_t, kMaxBits + 1> count_{};
    std::array<std::uint16_t, 288> symbol_{};
    std::array<std::uint16_t, 1U << kFastBits> fast_{};
};

constexpr std::array<std::uint16_t, 29> kLengthBase{3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                                    31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr std::array<std::uint8_t, 29> kLengthExtra{0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                                    2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr std::array<std::uint16_t, 30> kDistBase{1,   2,   3,   4,   5,   7,    9,    13,   17,   25,
                                                  33,  49,  65,  97,  129, 193,  257,  385,  513,  769,
                                                  1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr std::array<std::uint8_t, 30> kDistExtra{0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                                  6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

/// Decodes one block's symbols until end-of-block.
Result<void> codes(Bits& bits, const Huffman& lit, const Huffman& dist, std::string& out, std::size_t limit,
                   bool& exceeded) {
    for (;;) {
        const int sym = lit.decode(bits);
        if (bits.overrun()) {
            return fail("the compressed data ends early");
        }
        if (sym < 0) {
            return fail("invalid compressed data (unknown code)");
        }
        if (sym < 256) {
            if (out.size() >= limit) {
                exceeded = true;
                return fail("the data is larger than its recorded size");
            }
            out.push_back(static_cast<char>(sym));
            continue;
        }
        if (sym == 256) {
            return {};
        }
        const auto li = static_cast<std::size_t>(sym - 257);
        if (li >= kLengthBase.size()) {
            return fail("invalid compressed data (length code {})", sym);
        }
        const std::size_t len = kLengthBase[li] + bits.take(kLengthExtra[li]);
        const int dsym = dist.decode(bits);
        if (dsym < 0 || static_cast<std::size_t>(dsym) >= kDistBase.size()) {
            return fail("invalid compressed data (distance code)");
        }
        const auto di = static_cast<std::size_t>(dsym);
        const std::size_t distance = kDistBase[di] + bits.take(kDistExtra[di]);
        if (bits.overrun()) {
            return fail("the compressed data ends early");
        }
        if (distance > out.size()) {
            return fail("invalid compressed data (distance too far back)");
        }
        if (out.size() + len > limit) {
            exceeded = true;
            return fail("the data is larger than its recorded size");
        }
        const std::size_t start = out.size();
        out.resize(start + len);
        char* data = out.data();
        if (distance >= len) {
            std::memcpy(data + start, data + start - distance, len);
        } else {
            for (std::size_t i = 0; i < len; ++i) { // overlapping: repeats the last `distance` bytes
                data[start + i] = data[start + i - distance];
            }
        }
    }
}

const std::pair<Huffman, Huffman>& fixed_codes() {
    static const auto codes = [] {
        std::array<std::uint8_t, 288> lit{};
        for (std::size_t i = 0; i < lit.size(); ++i) {
            lit[i] = static_cast<std::uint8_t>(i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8);
        }
        std::array<std::uint8_t, 30> dist{};
        dist.fill(5);
        std::pair<Huffman, Huffman> out;
        out.first.build(lit);
        out.second.build(dist);
        return out;
    }();
    return codes;
}

Result<void> dynamic_block(Bits& bits, std::string& out, std::size_t limit, bool& exceeded) {
    const unsigned nlen = bits.take(5) + 257;
    const unsigned ndist = bits.take(5) + 1;
    const unsigned ncode = bits.take(4) + 4;
    if (nlen > 286 || ndist > 30) {
        return fail("invalid compressed data (too many codes)");
    }
    constexpr std::array<std::uint8_t, 19> kOrder{16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    std::array<std::uint8_t, 19> code_lengths{};
    for (unsigned i = 0; i < ncode; ++i) {
        code_lengths[kOrder[i]] = static_cast<std::uint8_t>(bits.take(3));
    }
    Huffman lencode;
    if (!lencode.build(code_lengths)) {
        return fail("invalid compressed data (code lengths)");
    }
    std::array<std::uint8_t, 286 + 30> lengths{};
    for (unsigned i = 0; i < nlen + ndist;) {
        const int sym = lencode.decode(bits);
        if (sym < 0 || bits.overrun()) {
            return fail("invalid compressed data (code lengths)");
        }
        if (sym < 16) {
            lengths[i++] = static_cast<std::uint8_t>(sym);
            continue;
        }
        std::uint8_t value = 0;
        unsigned repeat = 0;
        if (sym == 16) {
            if (i == 0) {
                return fail("invalid compressed data (repeat without a length)");
            }
            value = lengths[i - 1];
            repeat = 3 + bits.take(2);
        } else if (sym == 17) {
            repeat = 3 + bits.take(3);
        } else {
            repeat = 11 + bits.take(7);
        }
        if (i + repeat > nlen + ndist) {
            return fail("invalid compressed data (too many lengths)");
        }
        for (; repeat > 0; --repeat) {
            lengths[i++] = value;
        }
    }
    if (lengths[256] == 0) {
        return fail("invalid compressed data (no end-of-block code)");
    }
    Huffman lit;
    Huffman dist;
    if (!lit.build(std::span{lengths}.first(nlen)) || !dist.build(std::span{lengths}.subspan(nlen, ndist))) {
        return fail("invalid compressed data (over-subscribed code)");
    }
    return codes(bits, lit, dist, out, limit, exceeded);
}

// --- zip ----------------------------------------------------------------------

std::uint16_t u16(std::string_view s, std::size_t at) {
    return static_cast<std::uint16_t>(static_cast<unsigned char>(s[at]) | static_cast<unsigned char>(s[at + 1]) << 8);
}

std::uint32_t u32(std::string_view s, std::size_t at) {
    return static_cast<std::uint32_t>(u16(s, at)) | static_cast<std::uint32_t>(u16(s, at + 2)) << 16;
}

constexpr std::uint32_t kEndSignature = 0x06054b50;
constexpr std::uint32_t kCentralSignature = 0x02014b50;
constexpr std::uint32_t kLocalSignature = 0x04034b50;

/// A name that stays inside the destination directory.
bool safe_name(std::string_view name) {
    // The operating system ends a name at a NUL, so what follows one would escape the check below.
    if (name.empty() || name.front() == '/' || name.find('\\') != std::string_view::npos ||
        name.find(':') != std::string_view::npos || name.find('\0') != std::string_view::npos) {
        return false;
    }
    std::size_t start = 0;
    while (start <= name.size()) {
        const auto end = std::min(name.find('/', start), name.size());
        if (name.substr(start, end - start) == "..") {
            return false;
        }
        start = end + 1;
    }
    return true;
}

/// Decodes into `out`, returning the bytes of `data` used. `limit` is a size cap, not a
/// size to reserve: gzip has no reliable size up front. `exceeded` is set when that is why it failed.
Result<std::size_t> inflate_into(std::string_view data, std::size_t limit, std::string& out, bool& exceeded) {
    Bits bits{data};
    for (bool last = false; !last;) {
        last = bits.take(1) == 1;
        const auto type = bits.take(2);
        Result<void> block;
        if (type == 0) {
            bits.align();
            const auto len = bits.take(16);
            const auto nlen = bits.take(16);
            if (len != (~nlen & 0xffffU)) {
                return fail("invalid compressed data (stored block length)");
            }
            if (out.size() + len > limit) {
                exceeded = true;
                return fail("the data is larger than its recorded size");
            }
            for (std::uint32_t i = 0; i < len; ++i) {
                out.push_back(static_cast<char>(bits.take(8)));
            }
        } else if (type == 1) {
            block = codes(bits, fixed_codes().first, fixed_codes().second, out, limit, exceeded);
        } else if (type == 2) {
            block = dynamic_block(bits, out, limit, exceeded);
        } else {
            return fail("invalid compressed data (block type 3)");
        }
        if (!block) {
            return forward_error(block);
        }
        if (bits.overrun()) {
            return fail("the compressed data ends early");
        }
    }
    return bits.consumed();
}

} // namespace

Result<std::string> inflate(std::string_view data, std::size_t limit) {
    std::string out;
    if (limit != SIZE_MAX) {
        // Zip entries record their size, but the archive may lie: deflate can't expand more than 1032 times.
        out.reserve(std::min(limit, data.size() > SIZE_MAX / 1032 ? limit : data.size() * 1032));
    }
    bool exceeded = false;
    return inflate_into(data, limit, out, exceeded).transform([&](std::size_t) { return std::move(out); });
}

Result<Inflated> inflate_prefix(std::string_view data, std::size_t limit) {
    Inflated inflated;
    auto consumed = inflate_into(data, limit, inflated.data, inflated.exceeded);
    if (!consumed && !inflated.exceeded) {
        return forward_error(consumed);
    }
    inflated.consumed = consumed.value_or(0);
    return inflated;
}

Result<std::vector<Entry>> entries(std::string_view archive) {
    // The end-of-central-directory record is at the end, before a comment of up to 64 KiB.
    constexpr std::size_t kEndSize = 22;
    if (archive.size() < kEndSize) {
        return fail("not a zip archive (too short)");
    }
    std::size_t end = std::string_view::npos;
    const std::size_t lowest = archive.size() > kEndSize + 0xffff ? archive.size() - kEndSize - 0xffff : 0;
    for (std::size_t at = archive.size() - kEndSize + 1; at-- > lowest;) {
        if (u32(archive, at) == kEndSignature) {
            end = at;
            break;
        }
    }
    if (end == std::string_view::npos) {
        return fail("not a zip archive (no end of central directory)");
    }
    const std::uint16_t count = u16(archive, end + 10);
    const std::uint32_t cd_size = u32(archive, end + 12);
    const std::uint32_t cd_offset = u32(archive, end + 16);
    if (count == 0xffff || cd_offset == 0xffffffff) {
        return fail("ZIP64 archives are not supported");
    }
    if (u16(archive, end + 4) != 0 || u16(archive, end + 6) != 0) {
        return fail("multi-disk zip archives are not supported");
    }
    if (std::uint64_t{cd_offset} + cd_size > end) {
        return fail("corrupt zip archive (central directory out of range)");
    }
    std::vector<Entry> out;
    out.reserve(count);
    std::size_t at = cd_offset;
    for (std::uint16_t i = 0; i < count; ++i) {
        if (at + 46 > end || u32(archive, at) != kCentralSignature) {
            return fail("corrupt zip archive (central directory entry {})", i);
        }
        const auto made_by_host = static_cast<unsigned>(u16(archive, at + 4) >> 8);
        const auto flags = u16(archive, at + 8);
        const auto name_len = u16(archive, at + 28);
        const auto extra_len = u16(archive, at + 30);
        const auto comment_len = u16(archive, at + 32);
        const auto local = u32(archive, at + 42);
        if (at + 46 + name_len > end) {
            return fail("corrupt zip archive (central directory entry {})", i);
        }
        Entry e{
            .name = std::string{archive.substr(at + 46, name_len)},
            .method = u16(archive, at + 10),
            .crc = u32(archive, at + 16),
            .compressed_size = u32(archive, at + 20),
            .size = u32(archive, at + 24),
            .data_offset = 0,
            .mode = made_by_host == 3 ? u32(archive, at + 38) >> 16 : 0, // 3 = Unix
        };
        if ((flags & 1U) != 0) {
            return fail("`{}` in the zip archive is encrypted", e.name);
        }
        if (e.method != 0 && e.method != 8) {
            return fail("`{}` in the zip archive uses compression method {}; only stored and deflated are supported",
                        e.name, e.method);
        }
        // The data follows the local header, whose name and extra field lengths can
        // differ from the central directory's.
        if (std::uint64_t{local} + 30 > cd_offset || u32(archive, local) != kLocalSignature) {
            return fail("corrupt zip archive (local header of `{}`)", e.name);
        }
        e.data_offset = std::uint64_t{local} + 30 + u16(archive, local + 26) + u16(archive, local + 28);
        if (e.data_offset + e.compressed_size > cd_offset) {
            return fail("corrupt zip archive (data of `{}` out of range)", e.name);
        }
        out.push_back(std::move(e));
        at += 46U + name_len + extra_len + comment_len;
    }
    return out;
}

Result<std::string> read(std::string_view archive, const Entry& entry) {
    const auto data = archive.substr(static_cast<std::size_t>(entry.data_offset),
                                     static_cast<std::size_t>(entry.compressed_size));
    auto content = entry.method == 0 ? Result<std::string>{std::string{data}}
                                     : inflate(data, static_cast<std::size_t>(entry.size));
    return std::move(content)
        .and_then([&](std::string text) -> Result<std::string> {
            if (text.size() != entry.size) {
                return fail("its size is {} bytes instead of {}", text.size(), entry.size);
            }
            if (cx::archive::crc32(text) != entry.crc) {
                return fail("its CRC-32 does not match");
            }
            return text;
        })
        .transform_error(context(std::format("could not unpack `{}`", entry.name)));
}

Result<void> extract(std::string_view archive, const std::filesystem::path& dest, const archive::Limits& limits) {
    auto list = entries(archive);
    if (!list) {
        return forward_error(list);
    }
    // read() holds every entry to its recorded size, so their sum is what unpacking takes.
    if (auto ok = limits.check_entries(list->size()); !ok) {
        return ok;
    }
    std::uint64_t total = 0;
    for (const auto& entry : *list) {
        total += entry.size;
        if (auto ok = limits.check_path(entry.name).and_then([&] { return limits.check_size(total, archive.size()); });
            !ok) {
            return ok;
        }
    }
    for (const auto& entry : *list) {
        if (!safe_name(entry.name)) {
            return fail("the zip archive contains `{}`, which would be unpacked outside its directory", entry.name);
        }
        constexpr std::uint32_t kTypeMask = 0170000;
        constexpr std::uint32_t kSymlink = 0120000;
        if ((entry.mode & kTypeMask) == kSymlink) {
            return fail("the zip archive contains a symbolic link (`{}`), which cx does not unpack", entry.name);
        }
        const auto target = dest / std::filesystem::path{entry.name}.lexically_normal();
        if (entry.is_directory()) {
            if (auto r = fs::create_directories(target); !r) {
                return r;
            }
            continue;
        }
        auto content = read(archive, entry);
        if (!content) {
            return forward_error(content);
        }
        if (auto r = fs::write_file(target, *content); !r) {
            return r;
        }
        if ((entry.mode & 0111U) != 0) {
            using std::filesystem::perms;
            std::error_code ec;
            std::filesystem::permissions(target, perms::owner_exec | perms::group_exec | perms::others_exec,
                                         std::filesystem::perm_options::add, ec);
            if (ec) {
                return fail("could not make `{}` executable: {}", target.string(), ec.message());
            }
        }
    }
    return {};
}

namespace {

void put16(std::string& out, std::uint32_t value) {
    out += static_cast<char>(value & 0xffU);
    out += static_cast<char>((value >> 8) & 0xffU);
}

void put32(std::string& out, std::uint32_t value) {
    put16(out, value & 0xffffU);
    put16(out, value >> 16);
}

/** The MS-DOS time and date of a Unix time (two-second steps; 1980 is the earliest). */
std::pair<std::uint32_t, std::uint32_t> dos_time(std::int64_t mtime) {
    constexpr std::int64_t k1980 = 315532800;
    const auto text = time::format_rfc3339(std::max(mtime, k1980)); // "YYYY-MM-DDTHH:MM:SSZ"
    const auto number = [&](std::size_t at, std::size_t width) {
        std::uint32_t value = 0;
        for (std::size_t i = at; i < at + width; ++i) {
            value = value * 10 + static_cast<std::uint32_t>(text[i] - '0');
        }
        return value;
    };
    const auto year = std::min<std::uint32_t>(number(0, 4), 2107);
    const auto date = ((year - 1980) << 9) | (number(5, 2) << 5) | number(8, 2);
    const auto clock = (number(11, 2) << 11) | (number(14, 2) << 5) | (number(17, 2) / 2);
    return {clock, date};
}

} // namespace

Result<std::string> write(std::vector<File> files, std::int64_t mtime) {
    std::ranges::sort(files, {}, &File::path);
    const auto [clock, date] = dos_time(mtime);
    constexpr std::uint64_t kLimit = 0xffffffffU;
    std::string out;
    std::string central;
    for (const auto& file : files) {
        if (file.path.empty() || file.path.starts_with('/') || file.path.find('\\') != std::string::npos ||
            file.path.size() > 0xffffU) {
            return fail("`{}` can't be stored in a zip archive", file.path);
        }
        if (file.content.size() >= kLimit || out.size() >= kLimit) {
            return fail("`{}` doesn't fit in a zip archive without ZIP64 (4 GiB)", file.path);
        }
        auto data = deflate::compress(file.content);
        std::uint32_t method = 8;
        if (data.size() >= file.content.size()) {
            data = file.content;
            method = 0;
        }
        const auto crc = archive::crc32(file.content);
        const auto offset = static_cast<std::uint32_t>(out.size());
        const auto size = static_cast<std::uint32_t>(file.content.size());
        const auto compressed = static_cast<std::uint32_t>(data.size());
        const auto name_size = static_cast<std::uint32_t>(file.path.size());
        // Local file header.
        put32(out, 0x04034b50U);
        put16(out, 20);     // version needed: 2.0
        put16(out, 0x0800); // flags: UTF-8 names
        put16(out, method);
        put16(out, clock);
        put16(out, date);
        put32(out, crc);
        put32(out, compressed);
        put32(out, size);
        put16(out, name_size);
        put16(out, 0); // no extra field
        out += file.path;
        out += data;
        // Its central directory entry.
        put32(central, kCentralSignature);
        put16(central, (3U << 8) | 20U); // made by Unix, so the mode below counts
        put16(central, 20);
        put16(central, 0x0800);
        put16(central, method);
        put16(central, clock);
        put16(central, date);
        put32(central, crc);
        put32(central, compressed);
        put32(central, size);
        put16(central, name_size);
        put16(central, 0);                                                    // extra field
        put16(central, 0);                                                    // comment
        put16(central, 0);                                                    // disk
        put16(central, 0);                                                    // internal attributes
        put32(central, (0100000U | (file.executable ? 0755U : 0644U)) << 16); // regular file and its mode
        put32(central, offset);
        central += file.path;
    }
    if (out.size() + central.size() >= kLimit || files.size() > 0xffffU) {
        return fail("the files don't fit in a zip archive without ZIP64 (4 GiB, 65535 entries)");
    }
    const auto central_offset = static_cast<std::uint32_t>(out.size());
    out += central;
    put32(out, kEndSignature);
    put16(out, 0);
    put16(out, 0);
    put16(out, static_cast<std::uint32_t>(files.size()));
    put16(out, static_cast<std::uint32_t>(files.size()));
    put32(out, static_cast<std::uint32_t>(central.size()));
    put32(out, central_offset);
    put16(out, 0); // comment
    return out;
}

} // namespace cx::zip
