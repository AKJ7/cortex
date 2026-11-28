#include "test.hpp"

#include "cx/formats/signing.hpp"

#include <charconv>

using namespace cx;

namespace {

std::vector<std::uint8_t> unhex(std::string_view hex) {
    std::vector<std::uint8_t> out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        unsigned value = 0;
        std::from_chars(hex.data() + i, hex.data() + i + 2, value, 16);
        out.push_back(static_cast<std::uint8_t>(value));
    }
    return out;
}

std::string b64(std::string_view hex) {
    const auto bytes = unhex(hex);
    return signing::base64_encode(bytes.data(), bytes.size());
}

} // namespace

TEST_CASE("signing: base64") {
    const std::string text = "any carnal pleas";
    const auto* data = reinterpret_cast<const std::uint8_t*>(text.data());
    CHECK_EQ(signing::base64_encode(data, 16), "YW55IGNhcm5hbCBwbGVhcw==");
    CHECK_EQ(signing::base64_encode(data, 15), "YW55IGNhcm5hbCBwbGVh");
    CHECK_EQ(signing::base64_encode(data, 14), "YW55IGNhcm5hbCBwbGU=");
    const auto decoded = signing::base64_decode("YW55IGNhcm5hbCBwbGVhcw==");
    REQUIRE_OK(decoded);
    CHECK_EQ(std::string(decoded->begin(), decoded->end()), text);
    CHECK_ERR(signing::base64_decode("YW5*"));
    CHECK_ERR(signing::base64_decode("YW5"));
}

// RFC 8032, section 7.1, tests 1 and 2.
TEST_CASE("signing: Ed25519 test vectors") {
    struct Vector {
        std::string_view secret, public_key, message, signature;
    };
    const Vector vectors[] = {
        {"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
         "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
         "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f05"
         "95bbe24655141438e7a100b"},
        {"4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
         "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
         "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4"
         "302aeeb00d291612bb0c00"},
    };
    for (const auto& v : vectors) {
        const auto secret = signing::parse_secret_key("ed25519-secret:" + b64(v.secret));
        REQUIRE_OK(secret);
        const auto pub = signing::public_key(*secret);
        CHECK_EQ(signing::format_public_key(pub), "ed25519:" + b64(v.public_key));
        const auto message_bytes = unhex(v.message);
        const std::string message(message_bytes.begin(), message_bytes.end());
        CHECK_EQ(signing::sign(message, *secret), "ed25519:" + b64(v.signature) + "\n");
        CHECK_OK(signing::verify(message, "ed25519:" + b64(v.signature), {pub}, "test"));
        CHECK_ERR(signing::verify(message + "x", "ed25519:" + b64(v.signature), {pub}, "test"));
    }
}

TEST_CASE("signing: keys, files and rotation") {
    const auto key = signing::generate();
    const auto other = signing::generate();
    CHECK(signing::public_key(key) != signing::public_key(other));
    const auto round = signing::parse_secret_key(signing::format_secret_key(key));
    REQUIRE_OK(round);
    CHECK(signing::public_key(*round) == signing::public_key(key));
    const auto text = std::string{"[[version]]\nversion = \"1.0.0\"\n"};
    const auto sig = signing::sign(text, key);
    CHECK_OK(signing::verify(text, sig, {signing::public_key(key)}, "f"));
    CHECK_ERR(signing::verify(text, sig, {signing::public_key(other)}, "f"));
    // A file may carry several signatures (e.g. while keys rotate); one valid one is enough.
    CHECK_OK(signing::verify(text, signing::sign(text, other) + sig, {signing::public_key(key)}, "f"));
    CHECK_ERR(signing::verify(text, "", {signing::public_key(key)}, "f"));
    CHECK_ERR(signing::parse_public_key("ed25519:AAAA"));
    CHECK_ERR(signing::parse_public_key("rsa:" + signing::format_public_key(signing::public_key(key)).substr(8)));
}
