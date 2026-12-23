#include "auth/jwt.h"

#include <algorithm>

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/param_build.h>

#include "util/base64.h"

namespace tqtr {
namespace {

struct BnDeleter {
    void operator()(BIGNUM* b) const { BN_free(b); }
};
struct BldDeleter {
    void operator()(OSSL_PARAM_BLD* b) const { OSSL_PARAM_BLD_free(b); }
};
struct ParamDeleter {
    void operator()(OSSL_PARAM* p) const { OSSL_PARAM_free(p); }
};
struct PkeyCtxDeleter {
    void operator()(EVP_PKEY_CTX* c) const { EVP_PKEY_CTX_free(c); }
};
struct MdCtxDeleter {
    void operator()(EVP_MD_CTX* c) const { EVP_MD_CTX_free(c); }
};

std::unique_ptr<BIGNUM, BnDeleter> bn_from_b64url(std::string_view s) {
    const auto raw = base64_decode(s);
    if (!raw || raw->empty()) return nullptr;
    return std::unique_ptr<BIGNUM, BnDeleter>(
        BN_bin2bn(reinterpret_cast<const unsigned char*>(raw->data()), static_cast<int>(raw->size()), nullptr));
}

nlohmann::json decode_segment(std::string_view seg, const char* what) {
    const auto raw = base64_decode(seg);
    if (!raw) throw JwtError(std::string("malformed ") + what);
    auto j = nlohmann::json::parse(*raw, nullptr, false);
    if (j.is_discarded() || !j.is_object()) throw JwtError(std::string("malformed ") + what);
    return j;
}

bool verify_rs256(EVP_PKEY* key, std::string_view signed_part, std::string_view sig) {
    std::unique_ptr<EVP_MD_CTX, MdCtxDeleter> md(EVP_MD_CTX_new());
    if (!md) return false;
    if (EVP_DigestVerifyInit(md.get(), nullptr, EVP_sha256(), nullptr, key) != 1) return false;
    return EVP_DigestVerify(md.get(), reinterpret_cast<const unsigned char*>(sig.data()), sig.size(),
                            reinterpret_cast<const unsigned char*>(signed_part.data()), signed_part.size()) == 1;
}

bool audience_matches(const nlohmann::json& aud, const std::vector<std::string>& expected) {
    auto ok = [&](const nlohmann::json& v) {
        return v.is_string() && std::find(expected.begin(), expected.end(), v.get<std::string>()) != expected.end();
    };
    if (aud.is_string()) return ok(aud);
    if (aud.is_array()) return std::any_of(aud.begin(), aud.end(), ok);
    return false;
}

}  // namespace

PublicKey rsa_public_key_from_jwk(std::string_view n_b64url, std::string_view e_b64url) {
    auto n = bn_from_b64url(n_b64url);
    auto e = bn_from_b64url(e_b64url);
    if (!n || !e) return nullptr;
    std::unique_ptr<OSSL_PARAM_BLD, BldDeleter> bld(OSSL_PARAM_BLD_new());
    if (!bld || OSSL_PARAM_BLD_push_BN(bld.get(), OSSL_PKEY_PARAM_RSA_N, n.get()) != 1 ||
        OSSL_PARAM_BLD_push_BN(bld.get(), OSSL_PKEY_PARAM_RSA_E, e.get()) != 1) {
        return nullptr;
    }
    std::unique_ptr<OSSL_PARAM, ParamDeleter> params(OSSL_PARAM_BLD_to_param(bld.get()));
    std::unique_ptr<EVP_PKEY_CTX, PkeyCtxDeleter> ctx(EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr));
    if (!params || !ctx || EVP_PKEY_fromdata_init(ctx.get()) != 1) return nullptr;
    EVP_PKEY* pkey = nullptr;
    if (EVP_PKEY_fromdata(ctx.get(), &pkey, EVP_PKEY_PUBLIC_KEY, params.get()) != 1 || pkey == nullptr) {
        return nullptr;
    }
    return PublicKey(pkey, EVP_PKEY_free);
}

nlohmann::json verify_jwt(std::string_view token, KeyStore& keys, const JwtExpectations& expect, int64_t now_s) {
    if (token.empty()) throw JwtError("missing token");
    const std::size_t d1 = token.find('.');
    const std::size_t d2 = d1 == std::string_view::npos ? d1 : token.find('.', d1 + 1);
    if (d1 == std::string_view::npos || d2 == std::string_view::npos || token.find('.', d2 + 1) != std::string_view::npos) {
        throw JwtError("token must have three segments");
    }
    const std::string_view h64 = token.substr(0, d1);
    const std::string_view p64 = token.substr(d1 + 1, d2 - d1 - 1);
    const std::string_view s64 = token.substr(d2 + 1);
    if (h64.empty() || p64.empty() || s64.empty()) throw JwtError("empty segment");

    const nlohmann::json header = decode_segment(h64, "header");
    if (!header.contains("alg") || header["alg"] != "RS256") throw JwtError("alg must be RS256");
    if (!header.contains("kid") || !header["kid"].is_string()) throw JwtError("missing kid");
    const std::string kid = header["kid"].get<std::string>();

    PublicKey key = keys.find(kid);
    if (!key) {
        keys.refresh_if_allowed();
        key = keys.find(kid);
    }
    if (!key) throw JwtError("unknown kid");

    const auto sig = base64_decode(s64);
    if (!sig) throw JwtError("malformed signature");
    if (!verify_rs256(key.get(), token.substr(0, d2), *sig)) throw JwtError("bad signature");

    nlohmann::json payload = decode_segment(p64, "payload");
    if (!payload.contains("iss") || payload["iss"] != expect.issuer) throw JwtError("issuer mismatch");
    if (expect.audiences.empty() || !payload.contains("aud") || !audience_matches(payload["aud"], expect.audiences)) {
        throw JwtError("audience mismatch");
    }
    if (!payload.contains("exp") || !payload["exp"].is_number()) throw JwtError("missing exp");
    if (now_s > payload["exp"].get<int64_t>() + expect.leeway_s) throw JwtError("token expired");
    if (payload.contains("nbf")) {
        if (!payload["nbf"].is_number()) throw JwtError("malformed nbf");
        if (now_s + expect.leeway_s < payload["nbf"].get<int64_t>()) throw JwtError("token not yet valid");
    }
    return payload;
}

}  // namespace tqtr
