#include <stdexcept>
#include <string>

#include "crypto/secret_box.h"
#include "test_support.h"
#include "util/base64.h"

using namespace tqtr;

namespace {
const std::string kKey(32, 'k');
}

TEST_CASE("AES-256-GCM round trip") {
    SecretBox box(kKey);
    const std::string secret = "s_supersecret-value-0123456789";
    const std::string sealed = box.seal(secret, "secret:alice@example.com");
    CHECK(sealed.find(secret) == std::string::npos);
    const auto opened = box.open(sealed, "secret:alice@example.com");
    CHECK(opened.has_value());
    CHECK(opened.value_or("") == secret);
}

TEST_CASE("empty plaintext round trip") {
    SecretBox box(kKey);
    const auto opened = box.open(box.seal("", "aad"), "aad");
    CHECK(opened.has_value() && opened->empty());
}

TEST_CASE("random IV: sealing twice gives different ciphertexts") {
    SecretBox box(kKey);
    CHECK(box.seal("same", "aad") != box.seal("same", "aad"));
}

TEST_CASE("tampered ciphertext or tag fails to open") {
    SecretBox box(kKey);
    const std::string sealed = box.seal("hello world", "aad");
    auto raw = base64_decode(sealed).value();
    for (std::size_t pos : {std::size_t{0}, std::size_t{13}, raw.size() - 1}) {
        std::string bad = raw;
        bad[pos] = static_cast<char>(bad[pos] ^ 0x01);
        CHECK(!box.open(base64_encode(bad), "aad").has_value());
    }
    CHECK(!box.open("not base64 !!", "aad").has_value());
    CHECK(!box.open(base64_encode("short"), "aad").has_value());
}

TEST_CASE("AAD binds ciphertext to its owner") {
    SecretBox box(kKey);
    const std::string sealed = box.seal("alice-secret", "secret:alice@example.com");
    CHECK(!box.open(sealed, "secret:bob@example.com").has_value());
    CHECK(!box.open(sealed, "token:alice@example.com").has_value());
}

TEST_CASE("wrong key fails to open") {
    SecretBox a(kKey);
    SecretBox b(std::string(32, 'z'));
    CHECK(!b.open(a.seal("x", "aad"), "aad").has_value());
}

TEST_CASE("key must be exactly 32 bytes") {
    CHECK_THROWS_AS(SecretBox(std::string(31, 'k')), std::invalid_argument);
    CHECK_THROWS_AS(SecretBox(std::string(33, 'k')), std::invalid_argument);
    CHECK_THROWS_AS(SecretBox::from_base64("%%%"), std::invalid_argument);
    CHECK_THROWS_AS(SecretBox::from_base64(base64_encode(std::string(16, 'k'))), std::invalid_argument);
    const SecretBox ok = SecretBox::from_base64(base64_encode(kKey));
    CHECK(ok.open(ok.seal("v", ""), "").value_or("") == "v");
}

TEST_CASE("base64 helpers") {
    CHECK(base64_encode("foobar") == "Zm9vYmFy");
    CHECK(base64_encode("fo") == "Zm8=");
    CHECK(base64url_encode("\xfb\xff") == "-_8");
    CHECK(base64_decode("-_8").value_or("") == "\xfb\xff");
    CHECK(base64_decode("+/8=").value_or("") == "\xfb\xff");
    CHECK(!base64_decode("a").has_value());
    CHECK(!base64_decode("ab$d").has_value());
}

TEST_MAIN
