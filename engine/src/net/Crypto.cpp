#include "Crypto.h"
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <cstring>
#include <memory>

namespace voxel::net::crypto {

namespace {
struct PkeyFree { void operator()(EVP_PKEY* p) const { EVP_PKEY_free(p); } };
struct PkeyCtxFree { void operator()(EVP_PKEY_CTX* p) const { EVP_PKEY_CTX_free(p); } };
struct CipherCtxFree { void operator()(EVP_CIPHER_CTX* p) const { EVP_CIPHER_CTX_free(p); } };
using Pkey = std::unique_ptr<EVP_PKEY, PkeyFree>;
using PkeyCtx = std::unique_ptr<EVP_PKEY_CTX, PkeyCtxFree>;
using CipherCtx = std::unique_ptr<EVP_CIPHER_CTX, CipherCtxFree>;

void nonceFor(uint64_t counter, unsigned char nonce[12]) {
    std::memset(nonce, 0, 12);
    for (int i = 0; i < 8; ++i) nonce[4 + i] = static_cast<unsigned char>(counter >> (8 * i));
}
} // namespace

bool randomBytes(void* out, size_t n) { return RAND_bytes(static_cast<unsigned char*>(out), int(n)) == 1; }

KeyPair generateKeyPair() {
    KeyPair kp;
    PkeyCtx ctx(EVP_PKEY_CTX_new_id(EVP_PKEY_X25519, nullptr));
    EVP_PKEY* raw = nullptr;
    if (!ctx || EVP_PKEY_keygen_init(ctx.get()) != 1 || EVP_PKEY_keygen(ctx.get(), &raw) != 1) return kp;
    Pkey key(raw);
    size_t n = 32;
    EVP_PKEY_get_raw_private_key(key.get(), kp.priv.data(), &n);
    n = 32;
    EVP_PKEY_get_raw_public_key(key.get(), kp.pub.data(), &n);
    return kp;
}

bool x25519(const Key& priv, const Key& peerPub, Key& shared) {
    Pkey mine(EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, priv.data(), priv.size()));
    Pkey theirs(EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, peerPub.data(), peerPub.size()));
    if (!mine || !theirs) return false;
    PkeyCtx ctx(EVP_PKEY_CTX_new(mine.get(), nullptr));
    size_t n = shared.size();
    if (!ctx || EVP_PKEY_derive_init(ctx.get()) != 1 || EVP_PKEY_derive_set_peer(ctx.get(), theirs.get()) != 1 ||
        EVP_PKEY_derive(ctx.get(), shared.data(), &n) != 1 || n != shared.size())
        return false;
    uint8_t any = 0;
    for (uint8_t b : shared) any |= b;
    return any != 0; // a low-order public key gives all zeros
}

Key hmacSha256(std::span<const uint8_t> key, std::span<const uint8_t> data) {
    Key out{};
    unsigned int n = 0;
    HMAC(EVP_sha256(), key.data(), int(key.size()), data.data(), data.size(), out.data(), &n);
    return out;
}

void hkdf(std::span<const uint8_t> ikm, std::span<const uint8_t> salt, std::span<const uint8_t> info, std::span<uint8_t> out) {
    static const uint8_t zeros[32] = {};
    const Key prk = hmacSha256(salt.empty() ? std::span<const uint8_t>(zeros, 32) : salt, ikm);
    std::vector<uint8_t> block;
    Key t{};
    size_t done = 0;
    for (uint8_t i = 1; done < out.size(); ++i) {
        block.clear();
        if (i > 1) block.insert(block.end(), t.begin(), t.end());
        block.insert(block.end(), info.begin(), info.end());
        block.push_back(i);
        t = hmacSha256(prk, block);
        const size_t n = std::min(out.size() - done, t.size());
        std::memcpy(out.data() + done, t.data(), n);
        done += n;
    }
}

Key passwordKey(const std::string& password, uint32_t protocolId) {
    Key out{};
    if (password.empty()) return out;
    // A fixed salt per game: the key only feeds the session key derivation, never goes on the wire.
    uint8_t salt[12] = {'v', 'x', 'n', 'e', 't', '-', 'p', 'w'};
    std::memcpy(salt + 8, &protocolId, 4);
    PKCS5_PBKDF2_HMAC(password.data(), int(password.size()), salt, sizeof(salt), 200000, EVP_sha256(), int(out.size()), out.data());
    return out;
}

bool equal(const void* a, const void* b, size_t n) { return CRYPTO_memcmp(a, b, n) == 0; }

bool seal(const Key& key, uint64_t counter, std::span<const uint8_t> aad, std::span<const uint8_t> plain, std::vector<uint8_t>& out) {
    unsigned char nonce[12];
    nonceFor(counter, nonce);
    CipherCtx ctx(EVP_CIPHER_CTX_new());
    int n = 0;
    if (!ctx || EVP_EncryptInit_ex(ctx.get(), EVP_chacha20_poly1305(), nullptr, key.data(), nonce) != 1) return false;
    if (!aad.empty() && EVP_EncryptUpdate(ctx.get(), nullptr, &n, aad.data(), int(aad.size())) != 1) return false;
    const size_t start = out.size();
    out.resize(start + plain.size() + kTagSize);
    if (!plain.empty() && EVP_EncryptUpdate(ctx.get(), out.data() + start, &n, plain.data(), int(plain.size())) != 1) return false;
    if (EVP_EncryptFinal_ex(ctx.get(), out.data() + start + plain.size(), &n) != 1) return false;
    return EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_AEAD_GET_TAG, int(kTagSize), out.data() + start + plain.size()) == 1;
}

bool open(const Key& key, uint64_t counter, std::span<const uint8_t> aad, std::span<const uint8_t> sealed, std::vector<uint8_t>& out) {
    if (sealed.size() < kTagSize) return false;
    const size_t len = sealed.size() - kTagSize;
    unsigned char nonce[12];
    nonceFor(counter, nonce);
    CipherCtx ctx(EVP_CIPHER_CTX_new());
    int n = 0;
    if (!ctx || EVP_DecryptInit_ex(ctx.get(), EVP_chacha20_poly1305(), nullptr, key.data(), nonce) != 1) return false;
    if (!aad.empty() && EVP_DecryptUpdate(ctx.get(), nullptr, &n, aad.data(), int(aad.size())) != 1) return false;
    out.resize(len);
    if (len > 0 && EVP_DecryptUpdate(ctx.get(), out.data(), &n, sealed.data(), int(len)) != 1) return false;
    unsigned char tag[kTagSize];
    std::memcpy(tag, sealed.data() + len, kTagSize);
    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_AEAD_SET_TAG, int(kTagSize), tag) != 1) return false;
    unsigned char dummy[16];
    if (EVP_DecryptFinal_ex(ctx.get(), dummy, &n) != 1) {
        out.clear();
        return false;
    }
    return true;
}

} // namespace voxel::net::crypto
