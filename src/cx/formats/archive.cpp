/**
 * @file archive.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reproducible tar + gzip writing, and streaming tar extraction.
 */
#include "cx/formats/archive.hpp"

#include "cx/formats/deflate.hpp"
#include "cx/formats/zip.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <system_error>
#include <utility>

namespace cx::archive {
namespace {

constexpr std::size_t kBlock = 512;

/// Writes `value` as a zero-padded octal number of `width - 1` digits plus NUL.
void octal(std::string &header, std::size_t offset, std::size_t width, std::uint64_t value) {
    std::string digits(width - 1, '0');
    for (std::size_t i = width - 1; i-- > 0 && value != 0; value >>= 3) {
        digits[i] = static_cast<char>('0' + (value & 7U));
    }
    header.replace(offset, width - 1, digits);
    header[offset + width - 1] = '\0';
}

void field(std::string &header, std::size_t offset, std::string_view text) {
    header.replace(offset, text.size(), text);
}

/// ustar stores names up to 100 bytes, or up to 255 split at a `/` into prefix and name.
Result<std::pair<std::string, std::string>> split_name(const std::string &path) {
    if (path.size() <= 100) {
        return std::pair{std::string{}, path};
    }
    for (std::size_t slash = path.find('/'); slash != std::string::npos; slash = path.find('/', slash + 1)) {
        if (slash <= 155 && path.size() - slash - 1 <= 100) {
            return std::pair{path.substr(0, slash), path.substr(slash + 1)};
        }
    }
    return fail("`{}` is too long to be stored in a package archive (at most 255 bytes)", path);
}

std::array<std::uint32_t, 256> make_crc_table() {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i;
        for (int k = 0; k < 8; ++k) {
            c = (c & 1U) != 0 ? 0xEDB88320U ^ (c >> 1) : c >> 1;
        }
        table[i] = c;
    }
    return table;
}

void put_le32(std::string &out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        out += static_cast<char>((value >> (8 * i)) & 0xFFU);
    }
}

// --- reading -------------------------------------------------------------------------

std::uint32_t get_le(std::string_view data, std::size_t at, int bytes) {
    std::uint32_t value = 0;
    for (int i = bytes; i-- > 0;) {
        value = (value << 8) | static_cast<unsigned char>(data[at + static_cast<std::size_t>(i)]);
    }
    return value;
}

bool all_zero(std::string_view data) {
    return std::ranges::all_of(data, [](char c) { return c == '\0'; });
}

/// A header field up to its first NUL.
std::string_view text_field(std::string_view header, std::size_t offset, std::size_t width) {
    const auto field = header.substr(offset, width);
    return field.substr(0, field.find('\0'));
}

/// A numeric header field: octal digits ended by a space or NUL, or GNU's base-256
/// (big-endian, high bit of the first byte set) for values octal can't hold.
Result<std::uint64_t> number(std::string_view field) {
    if (!field.empty() && (static_cast<unsigned char>(field[0]) & 0x80U) != 0) {
        if (static_cast<unsigned char>(field[0]) == 0xffU) {
            return fail("a negative number");
        }
        std::uint64_t value = static_cast<unsigned char>(field[0]) & 0x7fU;
        for (const char c : field.substr(1)) {
            if ((value >> 56) != 0) {
                return fail("a number that is too large");
            }
            value = (value << 8) | static_cast<unsigned char>(c);
        }
        return value;
    }
    std::size_t i = 0;
    while (i < field.size() && field[i] == ' ') {
        ++i;
    }
    std::uint64_t value = 0;
    for (; i < field.size() && field[i] >= '0' && field[i] <= '7'; ++i) {
        if ((value >> 61) != 0) {
            return fail("a number that is too large");
        }
        value = value * 8 + static_cast<std::uint64_t>(field[i] - '0');
    }
    if (!std::ranges::all_of(field.substr(i), [](char c) { return c == ' ' || c == '\0'; })) {
        return fail("an invalid number");
    }
    return value;
}

/// Writers disagree on whether header bytes are summed as signed or unsigned chars.
bool checksum_ok(std::string_view header) {
    auto stored = number(header.substr(148, 8));
    if (!stored) {
        return false;
    }
    std::uint64_t unsigned_sum = 0;
    std::int64_t signed_sum = 0;
    for (std::size_t i = 0; i < kBlock; ++i) {
        const char c = i >= 148 && i < 156 ? ' ' : header[i];
        unsigned_sum += static_cast<unsigned char>(c);
        signed_sum += static_cast<signed char>(c);
    }
    return *stored == unsigned_sum || (signed_sum >= 0 && *stored == static_cast<std::uint64_t>(signed_sum));
}

/// The components of an entry's name without empty and `.` ones, or nothing for a
/// name that would leave the destination: absolute, with `..`, or with a separator or
/// drive letter Windows would honour.
std::optional<std::vector<std::string_view>> components(std::string_view name) {
    // The operating system ends a name at a NUL, so what follows one would escape the check below.
    if (name.empty() || name.front() == '/' || name.find('\\') != std::string_view::npos ||
        name.find('\0') != std::string_view::npos) {
        return std::nullopt;
    }
    std::vector<std::string_view> parts;
    for (std::size_t start = 0; start <= name.size();) {
        const auto end = std::min(name.find('/', start), name.size());
        const auto part = name.substr(start, end - start);
        start = end + 1;
        if (part.empty() || part == ".") {
            continue;
        }
#ifdef _WIN32
        if (part.find(':') != std::string_view::npos) {
            return std::nullopt;
        }
#endif
        if (part == "..") {
            return std::nullopt;
        }
        parts.push_back(part);
    }
    return parts;
}

std::string join(std::span<const std::string_view> parts) {
    std::string out;
    for (const auto part : parts) {
        if (!out.empty()) {
            out += '/';
        }
        out += part;
    }
    return out;
}

std::filesystem::path to_path(std::span<const std::string_view> parts) {
    std::filesystem::path out;
    for (const auto part : parts) {
        out /= std::filesystem::path{std::string{part}};
    }
    return out;
}

/// Whether a symbolic link at `link` (components below the destination) pointing to
/// `target` stays inside the destination.
bool link_stays_inside(std::span<const std::string_view> link, std::string_view target) {
    if (target.empty() || target.front() == '/' || target.find('\\') != std::string_view::npos ||
        target.find(':') != std::string_view::npos || target.find('\0') != std::string_view::npos) {
        return false;
    }
    std::size_t depth = link.size() - 1; // the link's directory
    for (std::size_t start = 0; start <= target.size();) {
        const auto end = std::min(target.find('/', start), target.size());
        const auto part = target.substr(start, end - start);
        start = end + 1;
        if (part == "..") {
            if (depth == 0) {
                return false;
            }
            --depth;
        } else if (!part.empty() && part != ".") {
            ++depth;
        }
    }
    return true;
}

/// The keys of a pax extended header (`<length> <key>=<value>\n` records) that cx uses.
struct Pax {
    std::optional<std::string> path;
    std::optional<std::string> linkpath;
    std::optional<std::uint64_t> size;
};

Result<void> read_pax(std::string_view data, Pax& pax) {
    while (!data.empty() && data.front() != '\0') {
        const auto space = data.find(' ');
        std::size_t length = 0;
        if (space == std::string_view::npos ||
            std::from_chars(data.data(), data.data() + space, length).ptr != data.data() + space ||
            length <= space + 1 || length > data.size() || data[length - 1] != '\n') {
            return fail("an invalid pax header");
        }
        const auto record = data.substr(space + 1, length - space - 2);
        const auto eq = record.find('=');
        if (eq == std::string_view::npos) {
            return fail("an invalid pax header");
        }
        const auto key = record.substr(0, eq);
        const auto value = record.substr(eq + 1);
        if (key == "path") {
            pax.path = std::string{value};
        } else if (key == "linkpath") {
            pax.linkpath = std::string{value};
        } else if (key == "size") {
            std::uint64_t size = 0;
            const auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), size);
            if (ec != std::errc{} || ptr != value.data() + value.size()) {
                return fail("an invalid pax header (size `{}`)", value);
            }
            pax.size = size;
        }
        data.remove_prefix(length);
    }
    return {};
}

Result<void> add_exec_bits(const std::filesystem::path& file) {
    using std::filesystem::perms;
    std::error_code ec;
    std::filesystem::permissions(file, perms::owner_exec | perms::group_exec | perms::others_exec,
                                 std::filesystem::perm_options::add, ec);
    if (ec) {
        return fail("could not make `{}` executable: {}", file.string(), ec.message());
    }
    return {};
}

struct Symlink {
    std::filesystem::path at;
    std::string target;
};

/// A symbolic link, or a copy of what it points to where links can't be made (Windows
/// without Developer Mode, some file systems).
Result<void> make_symlink(const Symlink& link) {
    std::error_code ec;
    if (auto r = fs::create_directories(link.at.parent_path()); !r) {
        return r;
    }
    // A later entry replaces an earlier file of the same name, as with `tar`.
    if (std::filesystem::symlink_status(link.at, ec).type() == std::filesystem::file_type::regular) {
        if (auto r = fs::remove_file(link.at); !r) {
            return r;
        }
    }
    const auto target = std::filesystem::path{link.target}.make_preferred();
    const auto resolved = link.at.parent_path() / target;
    if (fs::is_directory(resolved)) {
        std::filesystem::create_directory_symlink(target, link.at, ec);
    } else {
        std::filesystem::create_symlink(target, link.at, ec);
    }
    if (!ec) {
        return {};
    }
    std::error_code copy_ec;
    if (fs::exists(resolved)) {
        std::filesystem::copy(resolved, link.at, std::filesystem::copy_options::recursive, copy_ec);
        if (!copy_ec) {
            return {};
        }
    }
    return fail("could not create the symbolic link `{}`: {}", link.at.string(), ec.message());
}

} // namespace

Result<std::string> tar(std::vector<File> files, std::int64_t mtime) {
    std::ranges::sort(files, {}, &File::path);
    std::string out;
    for (const auto &file : files) {
        auto names = split_name(file.path);
        if (!names) {
            return forward_error(names);
        }
        std::string header(kBlock, '\0');
        field(header, 0, names->second);                      // name
        octal(header, 100, 8, file.executable ? 0755 : 0644); // mode
        octal(header, 108, 8, 0);                             // uid
        octal(header, 116, 8, 0);                             // gid
        octal(header, 124, 12, file.content.size());          // size
        octal(header, 136, 12, static_cast<std::uint64_t>(std::max<std::int64_t>(mtime, 0))); // mtime
        header[156] = '0';                                    // typeflag: regular file
        field(header, 257, std::string_view{"ustar\0", 6});   // magic
        field(header, 263, "00");                             // version
        field(header, 345, names->first);                     // prefix
        // The checksum is computed with its own field set to spaces.
        header.replace(148, 8, 8, ' ');
        std::uint64_t sum = 0;
        for (unsigned char c : header) {
            sum += c;
        }
        octal(header, 148, 7, sum);
        header[155] = ' ';
        out += header;
        out += file.content;
        out.append((kBlock - file.content.size() % kBlock) % kBlock, '\0');
    }
    out.append(2 * kBlock, '\0'); // end-of-archive marker
    return out;
}

std::uint32_t crc32(std::string_view data) {
    static const auto table = make_crc_table();
    std::uint32_t c = 0xFFFFFFFFU;
    for (unsigned char byte : data) {
        c = table[(c ^ byte) & 0xFFU] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFU;
}

std::string gzip(std::string_view data) {
    // RFC 1952 header: magic, deflate, no flags, mtime 0, no extra flags, OS "unknown".
    std::string out{"\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\xff", 10};
    out += deflate::compress(data);
    put_le32(out, crc32(data));
    put_le32(out, static_cast<std::uint32_t>(data.size() & 0xFFFFFFFFU));
    return out;
}

namespace {

/// gunzip() that says through `exceeded` whether `limit` is why it failed.
Result<std::string> gunzip_within(std::string_view data, std::size_t limit, bool& exceeded) {
    constexpr unsigned kExtra = 4;
    constexpr unsigned kName = 8;
    constexpr unsigned kComment = 16;
    constexpr unsigned kHeaderCrc = 2;
    std::string out;
    std::size_t pos = 0;
    do {
        // Some writers pad the file after the last member.
        if (pos != 0 && all_zero(data.substr(pos))) {
            break;
        }
        if (data.size() - pos < 18 || data[pos] != '\x1f' || data[pos + 1] != '\x8b') {
            return fail("not gzip data");
        }
        if (data[pos + 2] != 8) {
            return fail("the gzip data uses an unknown compression method");
        }
        const auto flags = static_cast<unsigned char>(data[pos + 3]);
        std::size_t at = pos + 10;
        if ((flags & kExtra) != 0) {
            at += 2 + get_le(data, at, 2);
        }
        for (const auto flag : {kName, kComment}) {
            if ((flags & flag) != 0 && at < data.size()) {
                const auto nul = data.find('\0', at);
                at = nul == std::string_view::npos ? data.size() : nul + 1;
            }
        }
        if ((flags & kHeaderCrc) != 0) {
            at += 2;
        }
        if (at >= data.size()) {
            return fail("the gzip data ends early");
        }
        auto inflated = zip::inflate_prefix(data.substr(at), limit - out.size());
        if (!inflated) {
            return fail("invalid gzip data: {}", inflated.error().message());
        }
        if (inflated->exceeded) {
            exceeded = true;
            return fail("the gzip data decompresses to more than {} bytes", limit);
        }
        at += inflated->consumed;
        if (data.size() - at < 8) {
            return fail("the gzip data ends early");
        }
        if (get_le(data, at, 4) != crc32(inflated->data)) {
            return fail("the gzip data is damaged (its CRC-32 doesn't match)");
        }
        if (get_le(data, at + 4, 4) != static_cast<std::uint32_t>(inflated->data.size() & 0xFFFFFFFFU)) {
            return fail("the gzip data is damaged (its size doesn't match)");
        }
        if (out.empty()) {
            out = std::move(inflated->data);
        } else {
            out += inflated->data;
        }
        pos = at + 8;
    } while (pos < data.size());
    return out;
}

} // namespace

Result<std::string> gunzip(std::string_view data, std::size_t limit) {
    bool exceeded = false;
    return gunzip_within(data, limit, exceeded);
}

Result<std::string> gunzip(std::string_view data, const Limits& limits) {
    const auto limit = static_cast<std::size_t>(std::min<std::uint64_t>(limits.size_for(data.size()), SIZE_MAX));
    bool exceeded = false;
    auto out = gunzip_within(data, limit, exceeded);
    if (exceeded && limit < UINT64_MAX) {
        if (auto named = limits.check_size(std::uint64_t{limit} + 1, data.size()); !named) {
            return forward_error(named);
        }
    }
    return out;
}

/// The state of a tar archive being unpacked as its bytes arrive.
struct Untar::State {
    std::filesystem::path dest;
    ExtractOptions options;
    std::map<std::string, bool> wanted; // entry -> found
    std::vector<Symlink> symlinks;
    Pax pax;
    std::optional<std::string> long_name;
    std::optional<std::string> long_link;

    std::string header;          // the header being collected
    std::uint64_t remaining = 0; // data bytes of the current entry still to come
    std::uint64_t padding = 0;   // then this many bytes up to the next block
    bool done = false;           // the end-of-archive marker was seen
    bool any_header = false;
    std::uint64_t entries = 0;
    std::uint64_t written = 0; // bytes of files, copies made for hard links included

    /// What happens to the current entry's data.
    enum class Mode { Skip, Meta, File } mode = Mode::Skip;
    char meta_type = 0;
    std::string meta; // a pax header or GNU long name
    std::ofstream file;
    std::filesystem::path file_path;
    bool executable = false;

    Result<void> begin_entry();
    Result<void> add_written(std::uint64_t bytes);
    Result<void> make_symlinks();
    Result<void> data(std::string_view bytes);
    Result<void> end_entry();
    [[nodiscard]] bool excluded(std::span<const std::string_view> kept) const;
};

bool Untar::State::excluded(std::span<const std::string_view> kept) const {
    if (options.keep.empty()) {
        return false;
    }
    const auto name = join(kept);
    return std::ranges::none_of(options.keep,
                                [&](const std::string& pattern) { return fs::glob_match(pattern, name); });
}

/// Counts bytes written to disk. The ratio is checked where the data is decompressed.
Result<void> Untar::State::add_written(std::uint64_t bytes) {
    written = bytes > UINT64_MAX - written ? UINT64_MAX : written + bytes;
    return written > options.limits.max_size ? options.limits.check_size(written, UINT64_MAX) : Result<void>{};
}

/// Makes the symbolic links. `link_stays_inside` checked each target as text, which only holds while the
/// path to the link and the part of the target before a `..` go through no other link: `c -> a/b/../..`
/// leaves the destination when `a/b` is itself a link.
Result<void> Untar::State::make_symlinks() {
    std::set<std::filesystem::path> links;
    for (const auto& link : symlinks) {
        links.insert(link.at);
    }
    const auto is_link = [&](const std::filesystem::path& p) {
        std::error_code ec;
        return links.contains(p) || std::filesystem::is_symlink(std::filesystem::symlink_status(p, ec));
    };
    for (const auto& link : symlinks) {
        const auto shown = link.at.lexically_relative(dest).generic_string();
        auto at = dest;
        for (const auto& part : link.at.parent_path().lexically_relative(dest)) {
            at /= part;
            if (is_link(at)) {
                return fail("the tar archive contains `{}` below the symbolic link `{}`", shown,
                            at.lexically_relative(dest).generic_string());
            }
        }
        auto step = link.at.parent_path();
        bool through_link = false;
        for (const auto& part : std::filesystem::path{link.target}) {
            if (part == "..") {
                if (through_link) {
                    return fail("the tar archive contains a symbolic link `{}` to `{}`, which goes up again after "
                                "another link, so it can leave the archive",
                                shown, link.target);
                }
                step = step.parent_path();
            } else if (!part.empty() && part != ".") {
                step /= part;
                through_link = through_link || is_link(step);
            }
        }
    }
    for (const auto& link : symlinks) {
        if (auto r = make_symlink(link); !r) {
            return r;
        }
    }
    return {};
}

Result<void> Untar::State::begin_entry() {
    mode = Mode::Skip;
    if (all_zero(header)) {
        done = true; // the end-of-archive marker
        return {};
    }
    if (!checksum_ok(header)) {
        if (!any_header) {
            return fail("not a tar archive");
        }
        return fail("the tar archive is damaged (a header's checksum is wrong)");
    }
    any_header = true;
    if (auto ok = options.limits.check_entries(++entries); !ok) {
        return ok;
    }
    const std::string_view h{header};
    const char type = h[156];
    const auto stored_name = text_field(h, 0, 100);
    auto size = pax.size ? Result<std::uint64_t>{*pax.size} : number(h.substr(124, 12));
    if (!size) {
        return fail("the tar archive's entry `{}` has {} as its size", stored_name, size.error().message());
    }
    // Links and directories have no data, whatever their size field says.
    remaining = type == '1' || type == '2' || type == '5' ? std::uint64_t{0} : *size;
    padding = (kBlock - remaining % kBlock) % kBlock;

    if (type == 'x' || type == 'L' || type == 'K') {
        if (remaining > (std::uint64_t{1} << 24)) {
            return fail("the tar archive has an extended header of {} bytes, more than cx reads", remaining);
        }
        mode = Mode::Meta;
        meta_type = type;
        meta.clear();
        return {};
    }
    if (type == 'g') {
        return {}; // global pax headers: nothing cx uses
    }

    std::string name;
    if (pax.path) {
        name = *pax.path;
    } else if (long_name) {
        name = *long_name;
    } else {
        const auto prefix = text_field(h, 345, 155);
        const bool posix = h.substr(257, 6) == std::string_view{"ustar\0", 6};
        name = posix && !prefix.empty() ? std::format("{}/{}", prefix, stored_name) : std::string{stored_name};
    }
    const std::string link = pax.linkpath ? *pax.linkpath
                             : long_link  ? *long_link
                                          : std::string{text_field(h, 157, 100)};
    pax = {};
    long_name.reset();
    long_link.reset();

    if (auto ok = options.limits.check_path(name).and_then([&] { return options.limits.check_path(link); }); !ok) {
        return ok;
    }
    const auto parts = components(name);
    if (!parts) {
        return fail("the tar archive contains `{}`, which would be unpacked outside its directory", name);
    }
    if (!wanted.empty()) {
        const auto it = wanted.find(join(*parts));
        if (it == wanted.end()) {
            return {};
        }
        it->second = true;
    }
    if (parts->size() <= options.strip_components) {
        return {};
    }
    const auto kept = std::span{*parts}.subspan(options.strip_components);
    if (excluded(kept)) {
        return {};
    }
    const auto target = dest / to_path(kept);
    std::erase_if(symlinks, [&](const Symlink& s) { return s.at == target; });

    if (type == '5') {
        return fs::create_directories(target);
    }
    if (type == '0' || type == '\0' || type == '7') {
        auto entry_mode = number(h.substr(100, 8));
        if (!entry_mode) {
            return fail("the tar archive's entry `{}` has {} as its mode", name, entry_mode.error().message());
        }
        if (auto r = fs::create_directories(target.parent_path()); !r) {
            return r;
        }
        // A later entry replaces an earlier one of the same name, as with `tar`.
        if (auto r = fs::remove_file(target); !r && fs::exists(target)) {
            return r;
        }
        file.open(target, std::ios::binary | std::ios::trunc);
        if (!file) {
            return fail("could not write `{}`", target.string());
        }
        file_path = target;
        executable = (*entry_mode & 0111U) != 0;
        mode = Mode::File;
        return {};
    }
    if (type == '1') {
        // A hard link names an earlier entry; a copy is portable and the same to a build.
        const auto source = components(link);
        if (!source || source->size() <= options.strip_components) {
            return fail("the tar archive contains a hard link `{}` to `{}`, which is not in it", name, link);
        }
        const auto source_kept = std::span{*source}.subspan(options.strip_components);
        const auto from = dest / to_path(source_kept);
        if (!fs::is_regular_file(from)) {
            if (excluded(source_kept)) {
                return {};
            }
            return fail("the tar archive contains a hard link `{}` to `{}`, which is not a file in it", name, link);
        }
        if (auto r = fs::create_directories(target.parent_path()); !r) {
            return r;
        }
        // Each copy takes disk space the archive's own size says nothing about.
        std::error_code ec;
        const auto bytes = std::filesystem::file_size(from, ec);
        if (ec) {
            return fail("could not read `{}`: {}", from.string(), ec.message());
        }
        if (auto ok = add_written(bytes); !ok) {
            return ok;
        }
        std::filesystem::copy_file(from, target, std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            return fail("could not copy `{}` to `{}`: {}", from.string(), target.string(), ec.message());
        }
        return {};
    }
    if (type == '2') {
        if (!link_stays_inside(kept, link)) {
            return fail("the tar archive contains a symbolic link `{}` to `{}`, which is outside the archive", name,
                        link);
        }
        symlinks.push_back({.at = target, .target = link});
        return {};
    }
    if (type == '3' || type == '4' || type == '6' || type == 'V') {
        return {}; // devices, FIFOs and volume labels: nothing to unpack
    }
    return fail("the tar archive contains `{}`, of a kind cx can't unpack (type `{}`)", name, type);
}

Result<void> Untar::State::data(std::string_view bytes) {
    if (mode == Mode::Meta) {
        meta += bytes;
    } else if (mode == Mode::File) {
        if (auto ok = add_written(bytes.size()); !ok) {
            return ok;
        }
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!file) {
            return fail("could not write `{}`", file_path.string());
        }
    }
    return {};
}

Result<void> Untar::State::end_entry() {
    const auto was = mode;
    mode = Mode::Skip;
    if (was == Mode::Meta) {
        if (meta_type == 'x') {
            if (auto r = read_pax(meta, pax); !r) {
                return fail("the tar archive has {}", r.error().message());
            }
        } else {
            (meta_type == 'L' ? long_name : long_link) = meta.substr(0, meta.find('\0'));
        }
    } else if (was == Mode::File) {
        file.close();
        if (!file) {
            return fail("could not write `{}`", file_path.string());
        }
        if (executable) {
            return add_exec_bits(file_path);
        }
    }
    return {};
}

Untar::Untar(std::filesystem::path dest, ExtractOptions options) : state_(std::make_unique<State>()) {
    state_->dest = std::move(dest);
    state_->options = std::move(options);
    for (const auto& name : state_->options.only) {
        if (auto parts = components(name)) {
            state_->wanted.emplace(join(*parts), false);
        }
    }
}

Untar::~Untar() = default;

Result<void> Untar::feed(std::string_view data) {
    auto& s = *state_;
    while (!data.empty() && !s.done) {
        if (s.remaining == 0 && s.padding == 0) {
            const auto take = std::min(kBlock - s.header.size(), data.size());
            s.header += data.substr(0, take);
            data.remove_prefix(take);
            if (s.header.size() < kBlock) {
                return {};
            }
            auto begun = s.begin_entry();
            s.header.clear();
            if (!begun) {
                return begun;
            }
            if (s.remaining == 0 && !s.done) {
                if (auto r = s.end_entry(); !r) {
                    return r;
                }
            }
            continue;
        }
        if (s.remaining > 0) {
            const auto take = static_cast<std::size_t>(std::min<std::uint64_t>(s.remaining, data.size()));
            if (auto r = s.data(data.substr(0, take)); !r) {
                return r;
            }
            data.remove_prefix(take);
            s.remaining -= take;
            if (s.remaining == 0) {
                if (auto r = s.end_entry(); !r) {
                    return r;
                }
            }
            continue;
        }
        const auto take = static_cast<std::size_t>(std::min<std::uint64_t>(s.padding, data.size()));
        data.remove_prefix(take);
        s.padding -= take;
    }
    return {};
}

Result<void> Untar::finish() {
    auto& s = *state_;
    if (!s.done && (!s.header.empty() || s.remaining > 0)) {
        if (s.file.is_open()) {
            s.file.close();
        }
        return fail("the tar archive ends early");
    }
    // Last, so no file of the archive is written through one of them.
    if (auto r = s.make_symlinks(); !r) {
        return r;
    }
    for (const auto& [name, found] : s.wanted) {
        if (!found) {
            return fail("the tar archive has no `{}`", name);
        }
    }
    return {};
}

Result<void> untar(std::string_view tar, const std::filesystem::path& dest, const ExtractOptions& options) {
    Untar extractor{dest, options};
    return extractor.feed(tar).and_then([&] { return extractor.finish(); });
}

Result<void> extract_tar_gz(std::string_view data, const std::filesystem::path& dest, const ExtractOptions& options) {
    return gunzip(data, options.limits).and_then([&](const std::string& tar) { return untar(tar, dest, options); });
}

Result<void> extract_tar_xz(const xz::Source& source, const std::filesystem::path& dest,
                            const ExtractOptions& options) {
    Untar extractor{dest, options};
    std::uint64_t packed = 0;
    std::uint64_t unpacked = 0;
    const xz::Source counted = [&]() -> Result<std::string_view> {
        return source().transform([&](std::string_view bytes) {
            packed += bytes.size();
            return bytes;
        });
    };
    return xz::decode(
               counted,
               [&](std::string_view bytes) {
                   unpacked += bytes.size();
                   return options.limits.check_size(unpacked, packed).and_then([&] { return extractor.feed(bytes); });
               },
               {.limit = UINT64_MAX, .max_dictionary = std::uint64_t{1} << 30})
        .and_then([&] { return extractor.finish(); });
}

Result<void> extract_tar_xz_file(const std::filesystem::path& archive, const std::filesystem::path& dest,
                                 const ExtractOptions& options) {
    std::ifstream in{archive, std::ios::binary};
    if (!in) {
        return fail("could not read `{}`", archive.string());
    }
    std::string buffer(std::size_t{1} << 20, '\0');
    const xz::Source source = [&]() -> Result<std::string_view> {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        if (in.bad()) {
            return fail("could not read `{}`", archive.string());
        }
        return std::string_view{buffer.data(), static_cast<std::size_t>(in.gcount())};
    };
    return extract_tar_xz(source, dest, options);
}

} // namespace cx::archive
