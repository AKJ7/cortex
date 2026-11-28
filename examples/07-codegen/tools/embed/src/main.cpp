// embed <input> <output header> <name>: writes `inline constexpr std::string_view <name>`
// with the input's contents.
#include <cstdio>
#include <fstream>
#include <iterator>
#include <print>
#include <string>

int main(int argc, char **argv) {
    if (argc != 4) {
        std::println(stderr, "usage: embed <input> <output> <name>");
        return 1;
    }
    std::ifstream in{argv[1], std::ios::binary};
    if (!in) {
        std::println(stderr, "embed: cannot read {}", argv[1]);
        return 1;
    }
    const std::string data{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
    std::string out = "#pragma once\n#include <string_view>\ninline constexpr std::string_view ";
    out += argv[3];
    out += " = \"";
    for (const unsigned char c : data) {
        if (c == '\\' || c == '"') {
            out += '\\';
            out += static_cast<char>(c);
        } else if (c == '\n') {
            out += "\\n";
        } else if (c < 0x20 || c >= 0x7f) {
            char escaped[8];
            std::snprintf(escaped, sizeof escaped, "\\%03o", c);
            out += escaped;
        } else {
            out += static_cast<char>(c);
        }
    }
    out += "\";\n";
    std::ofstream{argv[2], std::ios::binary} << out;
}
