#include <codec/codec.hpp>

#include <iostream>
#include <optional>
#include <string>
#include <string_view>

int main(int argc, char **argv) {
    const bool decode = argc == 3 && std::string_view{argv[1]} == "--decode";
    if (argc != 2 && !decode) {
        std::cerr << "usage: squeeze [--decode] <text>\n";
        return 2;
    }
    const std::optional<std::string> result = decode ? codec::decode(argv[2]) : codec::encode(argv[1]);
    if (!result) {
        std::cerr << (decode ? "not encoded text\n" : "only text without digits can be encoded\n");
        return 1;
    }
    std::cout << *result << '\n';
    return 0;
}
