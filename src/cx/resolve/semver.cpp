#include "cx/resolve/semver.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <ranges>
#include <tuple>

namespace cx {
namespace {

Result<std::uint64_t> parse_number(std::string_view text, std::string_view whole) {
    std::uint64_t value = 0;
    auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || ec != std::errc{} || ptr != text.data() + text.size()) {
        return fail("invalid version `{}`: `{}` is not a number", whole, text);
    }
    if (text.size() > 1 && text.front() == '0') {
        return fail("invalid version `{}`: numbers must not have leading zeros", whole);
    }
    return value;
}

bool is_identifier_char(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-';
}

Result<std::vector<Version::Identifier>> parse_prerelease(std::string_view text, std::string_view whole) {
    std::vector<Version::Identifier> out;
    for (auto part : text | std::views::split('.')) {
        const std::string_view id{part.begin(), part.end()};
        if (id.empty() || !std::ranges::all_of(id, is_identifier_char)) {
            return fail("invalid version `{}`: bad pre-release identifier `{}`", whole, id);
        }
        if (std::ranges::all_of(id, [](char c) { return c >= '0' && c <= '9'; })) {
            auto number = parse_number(id, whole);
            if (!number) {
                return forward_error(number);
            }
            out.emplace_back(*number);
        } else {
            out.emplace_back(std::string{id});
        }
    }
    return out;
}

std::strong_ordering compare_identifier(const Version::Identifier& a, const Version::Identifier& b) {
    if (a.index() != b.index()) {
        return a.index() <=> b.index(); // numeric (0) sorts before alphanumeric (1)
    }
    if (a.index() == 0) {
        return std::get<0>(a) <=> std::get<0>(b);
    }
    return std::get<1>(a).compare(std::get<1>(b)) <=> 0;
}

} // namespace

Result<Version> Version::parse(std::string_view text) {
    const std::string_view whole = text;
    Version v;
    if (auto plus = text.find('+'); plus != std::string_view::npos) {
        v.build = std::string{text.substr(plus + 1)};
        text = text.substr(0, plus);
        if (v.build.empty() || !std::ranges::all_of(v.build, [](char c) { return is_identifier_char(c) || c == '.'; })) {
            return fail("invalid version `{}`: bad build metadata", whole);
        }
    }
    std::string_view pre;
    if (auto dash = text.find('-'); dash != std::string_view::npos) {
        pre = text.substr(dash + 1);
        text = text.substr(0, dash);
        if (pre.empty()) {
            return fail("invalid version `{}`: empty pre-release", whole);
        }
    }
    std::vector<std::string_view> parts;
    for (auto part : text | std::views::split('.')) {
        parts.emplace_back(part.begin(), part.end());
    }
    if (parts.size() != 3) {
        return fail("invalid version `{}`: expected MAJOR.MINOR.PATCH", whole);
    }
    for (std::size_t i = 0; i < 3; ++i) {
        auto number = parse_number(parts[i], whole);
        if (!number) {
            return forward_error(number);
        }
        (i == 0 ? v.major : i == 1 ? v.minor : v.patch) = *number;
    }
    if (pre.empty()) {
        return v;
    }
    return parse_prerelease(pre, whole).transform([&](std::vector<Identifier> ids) {
        v.pre = std::move(ids);
        return std::move(v);
    });
}

Version Version::lowest() { return Version{0, 0, 0, {Identifier{std::uint64_t{0}}}, {}}; }

Version Version::successor() const {
    Version next{major, minor, patch, pre, {}};
    if (pre.empty()) {
        next.patch += 1;
        next.pre = {Identifier{std::uint64_t{0}}};
    } else {
        next.pre.emplace_back(std::uint64_t{0});
    }
    return next;
}

std::string Version::to_string() const {
    std::string out = std::format("{}.{}.{}", major, minor, patch);
    for (std::size_t i = 0; i < pre.size(); ++i) {
        out += i == 0 ? '-' : '.';
        out += pre[i].index() == 0 ? std::to_string(std::get<0>(pre[i])) : std::get<1>(pre[i]);
    }
    if (!build.empty()) {
        out += '+' + build;
    }
    return out;
}

std::strong_ordering operator<=>(const Version& a, const Version& b) {
    if (auto c = std::tie(a.major, a.minor, a.patch) <=> std::tie(b.major, b.minor, b.patch); c != 0) {
        return c;
    }
    // A release sorts after all of its pre-releases.
    if (a.pre.empty() || b.pre.empty()) {
        return b.pre.size() == a.pre.size() ? std::strong_ordering::equal
                                            : (a.pre.empty() ? std::strong_ordering::greater
                                                             : std::strong_ordering::less);
    }
    for (std::size_t i = 0; i < std::min(a.pre.size(), b.pre.size()); ++i) {
        if (auto c = compare_identifier(a.pre[i], b.pre[i]); c != 0) {
            return c;
        }
    }
    return a.pre.size() <=> b.pre.size();
}

} // namespace cx
