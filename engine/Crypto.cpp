//
// Mesh25 — Crypto.cpp  (Ed25519 via OpenSSL 3 EVP)
//
#include "Crypto.h"
#include "Hex.h"
#include <openssl/evp.h>
#include <stdexcept>
#include <cctype>

namespace mesh25 {

KeyPair generateKeyPair()
{
    EVP_PKEY *pkey = nullptr;
    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
    if (!ctx) throw std::runtime_error("Crypto: EVP_PKEY_CTX_new_id failed");
    if (EVP_PKEY_keygen_init(ctx) <= 0 || EVP_PKEY_keygen(ctx, &pkey) <= 0) {
        EVP_PKEY_CTX_free(ctx);
        throw std::runtime_error("Crypto: Ed25519 keygen failed");
    }
    EVP_PKEY_CTX_free(ctx);

    unsigned char priv[32], pub[32];
    size_t plen = sizeof(priv), publen = sizeof(pub);
    if (EVP_PKEY_get_raw_private_key(pkey, priv, &plen) <= 0 ||
        EVP_PKEY_get_raw_public_key(pkey, pub, &publen) <= 0) {
        EVP_PKEY_free(pkey);
        throw std::runtime_error("Crypto: could not export raw keys");
    }
    EVP_PKEY_free(pkey);
    return { toHex(pub, publen), toHex(priv, plen) };
}

std::vector<uint8_t> sign(const std::string &message, const std::string &privateHex)
{
    auto seed = fromHex(privateHex);
    EVP_PKEY *pkey = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr,
                                                  seed.data(), seed.size());
    if (!pkey) throw std::runtime_error("Crypto: bad private key");

    EVP_MD_CTX *md = EVP_MD_CTX_new();
    std::vector<uint8_t> sig;
    bool ok = md
        && EVP_DigestSignInit(md, nullptr, nullptr, nullptr, pkey) == 1;
    size_t siglen = 0;
    if (ok) ok = EVP_DigestSign(md, nullptr, &siglen,
                                (const unsigned char *)message.data(), message.size()) == 1;
    if (ok) {
        sig.resize(siglen);
        ok = EVP_DigestSign(md, sig.data(), &siglen,
                            (const unsigned char *)message.data(), message.size()) == 1;
        if (ok) sig.resize(siglen);
    }
    if (md) EVP_MD_CTX_free(md);
    EVP_PKEY_free(pkey);
    if (!ok) throw std::runtime_error("Crypto: sign failed");
    return sig;
}

std::string fingerprint(const std::string &publicHex)
{
    std::vector<uint8_t> bytes;
    try { bytes = fromHex(publicHex); } catch (...) { return "--------"; }
    unsigned char md[EVP_MAX_MD_SIZE]; unsigned int len = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), md, &len, EVP_sha256(), nullptr) != 1)
        return "--------";
    std::string h = toHex(md, 4);                 // first 4 bytes -> 8 hex
    for (char &c : h) c = (char)std::toupper((unsigned char)c);
    return h.substr(0, 4) + "-" + h.substr(4, 4);
}

bool verify(const std::string &message, const std::vector<uint8_t> &signature,
            const std::string &publicHex)
{
    std::vector<uint8_t> pub;
    try { pub = fromHex(publicHex); } catch (...) { return false; }
    EVP_PKEY *pkey = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr,
                                                 pub.data(), pub.size());
    if (!pkey) return false;

    EVP_MD_CTX *md = EVP_MD_CTX_new();
    int rc = -1;
    if (md && EVP_DigestVerifyInit(md, nullptr, nullptr, nullptr, pkey) == 1)
        rc = EVP_DigestVerify(md, signature.data(), signature.size(),
                              (const unsigned char *)message.data(), message.size());
    if (md) EVP_MD_CTX_free(md);
    EVP_PKEY_free(pkey);
    return rc == 1;
}

} // namespace mesh25
