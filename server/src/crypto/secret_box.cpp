#include "crypto/secret_box.h"

#include <algorithm>
#include <array>
#include <memory>
#include <stdexcept>

#include <openssl/evp.h>
#include <openssl/rand.h>

#include "util/base64.h"

namespace tqtr {
namespace {

constexpr int kIvLen = 12;
constexpr int kTagLen = 16;

struct CtxDeleter {
    void operator()(EVP_CIPHER_CTX* c) const { EVP_CIPHER_CTX_free(c); }
};
using CtxPtr = std::unique_ptr<EVP_CIPHER_CTX, CtxDeleter>;

const unsigned char* u8(std::string_view s) { return reinterpret_cast<const unsigned char*>(s.data()); }

}  // namespace

SecretBox::SecretBox(std::string key) : key_(std::move(key)) {
    if (key_.size() != 32) throw std::invalid_argument("AES-256-GCM key must be 32 bytes");
}

SecretBox SecretBox::from_base64(std::string_view key_b64) {
    auto raw = base64_decode(key_b64);
    if (!raw) throw std::invalid_argument("TQTR_SECRET_KEY is not valid base64");
    return SecretBox(std::move(*raw));
}

std::string SecretBox::seal(std::string_view plaintext, std::string_view aad) const {
    std::array<unsigned char, kIvLen> iv{};
    if (RAND_bytes(iv.data(), kIvLen) != 1) throw std::runtime_error("RAND_bytes failed");

    CtxPtr ctx(EVP_CIPHER_CTX_new());
    if (!ctx) throw std::runtime_error("EVP_CIPHER_CTX_new failed");
    std::string out(kIvLen + plaintext.size() + kTagLen, '\0');
    auto* buf = reinterpret_cast<unsigned char*>(out.data());
    std::copy(iv.begin(), iv.end(), buf);

    int len = 0;
    bool ok = EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, kIvLen, nullptr) == 1 &&
              EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr, u8(key_), iv.data()) == 1;
    if (ok && !aad.empty()) {
        ok = EVP_EncryptUpdate(ctx.get(), nullptr, &len, u8(aad), static_cast<int>(aad.size())) == 1;
    }
    int written = 0;
    if (ok && !plaintext.empty()) {
        ok = EVP_EncryptUpdate(ctx.get(), buf + kIvLen, &len, u8(plaintext), static_cast<int>(plaintext.size())) == 1;
        written = len;
    }
    ok = ok && EVP_EncryptFinal_ex(ctx.get(), buf + kIvLen + written, &len) == 1;
    ok = ok && EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, kTagLen, buf + kIvLen + plaintext.size()) == 1;
    if (!ok) throw std::runtime_error("AES-GCM encryption failed");
    return base64_encode(out);
}

std::optional<std::string> SecretBox::open(std::string_view sealed, std::string_view aad) const {
    const auto raw = base64_decode(sealed);
    if (!raw || raw->size() < static_cast<std::size_t>(kIvLen + kTagLen)) return std::nullopt;
    const auto* in = reinterpret_cast<const unsigned char*>(raw->data());
    const std::size_t ct_len = raw->size() - kIvLen - kTagLen;

    CtxPtr ctx(EVP_CIPHER_CTX_new());
    if (!ctx) return std::nullopt;
    std::string out(ct_len, '\0');
    auto* obuf = reinterpret_cast<unsigned char*>(out.data());
    std::array<unsigned char, kTagLen> tag{};
    std::copy(in + kIvLen + ct_len, in + raw->size(), tag.begin());

    int len = 0;
    bool ok = EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, kIvLen, nullptr) == 1 &&
              EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr, u8(key_), in) == 1;
    if (ok && !aad.empty()) {
        ok = EVP_DecryptUpdate(ctx.get(), nullptr, &len, u8(aad), static_cast<int>(aad.size())) == 1;
    }
    int written = 0;
    if (ok && ct_len > 0) {
        ok = EVP_DecryptUpdate(ctx.get(), obuf, &len, in + kIvLen, static_cast<int>(ct_len)) == 1;
        written = len;
    }
    ok = ok && EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, kTagLen, tag.data()) == 1;
    ok = ok && EVP_DecryptFinal_ex(ctx.get(), obuf + written, &len) > 0;
    if (!ok) return std::nullopt;
    return out;
}

}  // namespace tqtr
