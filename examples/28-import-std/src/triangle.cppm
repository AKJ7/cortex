export module triangle;

import std;

export namespace triangle {

struct Sides {
    double a;
    double b;
    double c;
};

std::optional<Sides> parse(std::span<const std::string_view> words) {
    if (words.size() != 3) {
        return std::nullopt;
    }
    std::array<double, 3> values{};
    for (std::size_t i = 0; i < words.size(); ++i) {
        const auto *end = words[i].data() + words[i].size();
        if (std::from_chars(words[i].data(), end, values[i]).ptr != end || values[i] <= 0) {
            return std::nullopt;
        }
    }
    std::ranges::sort(values);
    if (values[0] + values[1] <= values[2]) {
        return std::nullopt;
    }
    return Sides{values[0], values[1], values[2]};
}

double perimeter(const Sides &s) {
    return s.a + s.b + s.c;
}

// Heron's formula.
double area(const Sides &s) {
    const double p = perimeter(s) / 2;
    return std::sqrt(p * (p - s.a) * (p - s.b) * (p - s.c));
}

} // namespace triangle
