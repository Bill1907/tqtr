#include <map>
#include <memory>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>

#include "auth/access.h"
#include "auth/jwks.h"
#include "auth/jwt.h"
#include "jwt_support.h"
#include "test_support.h"
#include "util/base64.h"

using namespace tqtr;
using namespace tq_test;
using json = nlohmann::json;

namespace {

const std::string kTeam = "team.cloudflareaccess.com";
const std::string kIssuer = "https://" + kTeam;
const std::string kApiAud = "api-aud-123";
const std::string kWebAud = "web-aud-456";
constexpr int64_t kNow = 1800000000;

std::string bn_param_b64url(EVP_PKEY* key, const char* name) {
    BIGNUM* bn = nullptr;
    EVP_PKEY_get_bn_param(key, name, &bn);
    std::string bytes(static_cast<std::size_t>(BN_num_bytes(bn)), '\0');
    BN_bn2bin(bn, reinterpret_cast<unsigned char*>(bytes.data()));
    BN_free(bn);
    return base64url_encode(bytes);
}

json base_payload(const std::string& aud) {
    return {{"iss", kIssuer}, {"aud", json::array({aud})}, {"exp", kNow + 600}, {"iat", kNow - 10},
            {"nbf", kNow - 10}, {"email", "Alice@Example.com"}, {"sub", "user-1"}};
}

struct Fixture {
    PublicKey signer = make_rsa();
    PublicKey attacker = make_rsa();
    StaticKeys keys;
    JwtExpectations api{kIssuer, {kApiAud}, 30};

    Fixture() {
        keys.keys["k1"] = rsa_public_key_from_jwk(bn_param_b64url(signer.get(), OSSL_PKEY_PARAM_RSA_N),
                                                  bn_param_b64url(signer.get(), OSSL_PKEY_PARAM_RSA_E));
    }
    std::string token(const json& payload, const std::string& kid = "k1") {
        return make_token(signer.get(), header_for(kid), payload);
    }
};

}  // namespace

TEST_CASE("valid RS256 token verifies and returns claims") {
    Fixture f;
    CHECK(f.keys.keys["k1"] != nullptr);
    const json p = verify_jwt(f.token(base_payload(kApiAud)), f.keys, f.api, kNow);
    CHECK(p["email"] == "Alice@Example.com");
}

TEST_CASE("forged signature (different key, same kid) is rejected") {
    Fixture f;
    const std::string forged = make_token(f.attacker.get(), header_for("k1"), base_payload(kApiAud));
    CHECK_THROWS_AS(verify_jwt(forged, f.keys, f.api, kNow), JwtError);
}

TEST_CASE("tampered payload is rejected") {
    Fixture f;
    const std::string good = f.token(base_payload(kApiAud));
    json evil = base_payload(kApiAud);
    evil["email"] = "mallory@example.com";
    const std::size_t d1 = good.find('.');
    const std::size_t d2 = good.find('.', d1 + 1);
    const std::string tampered = good.substr(0, d1 + 1) + base64url_encode(evil.dump()) + good.substr(d2);
    CHECK_THROWS_AS(verify_jwt(tampered, f.keys, f.api, kNow), JwtError);
}

TEST_CASE("expired token is rejected; small clock skew is tolerated") {
    Fixture f;
    json p = base_payload(kApiAud);
    p["exp"] = kNow - 3600;
    CHECK_THROWS_AS(verify_jwt(f.token(p), f.keys, f.api, kNow), JwtError);
    p["exp"] = kNow - 10;
    CHECK(verify_jwt(f.token(p), f.keys, f.api, kNow).contains("email"));
}

TEST_CASE("missing exp is rejected") {
    Fixture f;
    json p = base_payload(kApiAud);
    p.erase("exp");
    CHECK_THROWS_AS(verify_jwt(f.token(p), f.keys, f.api, kNow), JwtError);
}

TEST_CASE("nbf in the future is rejected") {
    Fixture f;
    json p = base_payload(kApiAud);
    p["nbf"] = kNow + 3600;
    CHECK_THROWS_AS(verify_jwt(f.token(p), f.keys, f.api, kNow), JwtError);
}

TEST_CASE("audience mismatch is rejected; string or array aud accepted") {
    Fixture f;
    CHECK_THROWS_AS(verify_jwt(f.token(base_payload("other-app")), f.keys, f.api, kNow), JwtError);
    json p = base_payload(kApiAud);
    p["aud"] = kApiAud;
    CHECK(!verify_jwt(f.token(p), f.keys, f.api, kNow).is_null());
    p["aud"] = json::array({"x", kApiAud});
    CHECK(!verify_jwt(f.token(p), f.keys, f.api, kNow).is_null());
    JwtExpectations none{kIssuer, {}, 30};
    CHECK_THROWS_AS(verify_jwt(f.token(base_payload(kApiAud)), f.keys, none, kNow), JwtError);
}

TEST_CASE("issuer mismatch is rejected") {
    Fixture f;
    json p = base_payload(kApiAud);
    p["iss"] = "https://evil.cloudflareaccess.com";
    CHECK_THROWS_AS(verify_jwt(f.token(p), f.keys, f.api, kNow), JwtError);
}

TEST_CASE("non-RS256 algorithms are rejected") {
    Fixture f;
    const json payload = base_payload(kApiAud);
    const std::string none_token = base64url_encode(json{{"alg", "none"}, {"kid", "k1"}}.dump()) + "." +
                                   base64url_encode(payload.dump()) + ".x";
    CHECK_THROWS_AS(verify_jwt(none_token, f.keys, f.api, kNow), JwtError);
    const std::string hs = make_token(f.signer.get(), json{{"alg", "HS256"}, {"kid", "k1"}}, payload);
    CHECK_THROWS_AS(verify_jwt(hs, f.keys, f.api, kNow), JwtError);
}

TEST_CASE("unknown kid triggers one refresh then fails") {
    Fixture f;
    CHECK_THROWS_AS(verify_jwt(f.token(base_payload(kApiAud), "nope"), f.keys, f.api, kNow), JwtError);
    CHECK(f.keys.refreshes == 1);
}

TEST_CASE("malformed tokens are rejected") {
    Fixture f;
    CHECK_THROWS_AS(verify_jwt("", f.keys, f.api, kNow), JwtError);
    CHECK_THROWS_AS(verify_jwt("a.b", f.keys, f.api, kNow), JwtError);
    CHECK_THROWS_AS(verify_jwt("a.b.c.d", f.keys, f.api, kNow), JwtError);
    CHECK_THROWS_AS(verify_jwt("!!.??.**", f.keys, f.api, kNow), JwtError);
    CHECK(rsa_public_key_from_jwk("", "AQAB") == nullptr);
}

TEST_CASE("JWKS document parsing and refetch cooldown") {
    Fixture f;
    const json doc = {{"keys",
                       json::array({{{"kid", "k1"},
                                     {"kty", "RSA"},
                                     {"alg", "RS256"},
                                     {"n", bn_param_b64url(f.signer.get(), OSSL_PKEY_PARAM_RSA_N)},
                                     {"e", bn_param_b64url(f.signer.get(), OSSL_PKEY_PARAM_RSA_E)}},
                                    {{"kid", "ec"}, {"kty", "EC"}}})}};
    CHECK(parse_jwks(doc.dump()).size() == 1);
    int fetches = 0;
    JwksKeyStore store([&]() -> std::optional<std::string> {
        ++fetches;
        return doc.dump();
    });
    CHECK(verify_jwt(f.token(base_payload(kApiAud)), store, f.api, kNow).contains("email"));
    for (int i = 0; i < 5; ++i) {
        CHECK_THROWS_AS(verify_jwt(f.token(base_payload(kApiAud), "forged-kid"), store, f.api, kNow), JwtError);
    }
    CHECK(fetches == 1);  // initial load only; forged kids inside the cooldown do not refetch
}

TEST_CASE("Access: direct browser assertion uses its email (lower-cased)") {
    Fixture f;
    AccessAuthenticator auth(AccessConfig{kTeam, {kApiAud}, {kWebAud}, "svc-id.access"}, f.keys);
    CHECK(auth.authenticate(f.token(base_payload(kApiAud)), "", kNow) == "alice@example.com");
}

TEST_CASE("Access: service token + verified user assertion (proxy path)") {
    Fixture f;
    AccessAuthenticator auth(AccessConfig{"https://" + kTeam + "/", {kApiAud}, {kWebAud}, "svc-id.access"}, f.keys);
    json svc = base_payload(kApiAud);
    svc.erase("email");
    svc["common_name"] = "svc-id.access";
    svc["sub"] = "";
    const std::string outer = f.token(svc);
    const std::string user = f.token(base_payload(kWebAud));
    CHECK(auth.authenticate(outer, user, kNow) == "alice@example.com");

    // user assertion minted for the API app instead of the web app
    CHECK_API_ERROR(auth.authenticate(outer, f.token(base_payload(kApiAud)), kNow), 401, "unauthorized");
    // missing user assertion
    CHECK_API_ERROR(auth.authenticate(outer, "", kNow), 401, "unauthorized");
    // forged user assertion
    CHECK_API_ERROR(auth.authenticate(outer, make_token(f.attacker.get(), header_for("k1"), base_payload(kWebAud)), kNow),
                    401, "unauthorized");
    // another service token
    json other = svc;
    other["common_name"] = "someone-else.access";
    CHECK_API_ERROR(auth.authenticate(f.token(other), user, kNow), 401, "unauthorized");
    // expired outer assertion
    json expired = svc;
    expired["exp"] = kNow - 3600;
    CHECK_API_ERROR(auth.authenticate(f.token(expired), user, kNow), 401, "unauthorized");
    // no assertion at all
    CHECK_API_ERROR(auth.authenticate("", "", kNow), 401, "unauthorized");
    // no service token configured: nobody may use the proxy path
    AccessAuthenticator unset(AccessConfig{kTeam, {kApiAud}, {kWebAud}, ""}, f.keys);
    CHECK_API_ERROR(unset.authenticate(outer, user, kNow), 401, "unauthorized");
}

TEST_MAIN
