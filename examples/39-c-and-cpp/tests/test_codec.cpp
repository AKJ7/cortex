#include <codec/codec.hpp>

#include <string>

int main() {
    const std::string long_run(300, 'x');
    const bool ok = codec::encode("aaabccdd") == "3a1b2c2d" && codec::decode("3a1b2c2d") == "aaabccdd" &&
                    codec::encode("") == "" && codec::encode(long_run) == "300x" && codec::decode("300x") == long_run &&
                    !codec::encode("route 66") && !codec::decode("a3") && !codec::decode("3") && !codec::decode("0a");
    return ok ? 0 : 1;
}
