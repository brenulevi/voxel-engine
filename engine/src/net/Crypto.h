#pragma once
// Internal to the net module: the few primitives the session protocol needs, on OpenSSL's libcrypto
// (X25519 key exchange, HKDF/HMAC-SHA256, ChaCha20-Poly1305, PBKDF2 for passwords).
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace voxel::net::crypto {

using Key = std::array<uint8_t, 32>;
constexpr size_t kTagSize = 16;

struct KeyPair {
    Key priv{}, pub{};
};

bool randomBytes(void* out, size_t n);
KeyPair generateKeyPair();
// False if the peer's key is bad (the shared secret would be all zeros).
bool x25519(const Key& priv, const Key& peerPub, Key& shared);
Key hmacSha256(std::span<const uint8_t> key, std::span<const uint8_t> data);
// HKDF-SHA256 (RFC 5869): `out` bytes from input key material, salt and info.
void hkdf(std::span<const uint8_t> ikm, std::span<const uint8_t> salt, std::span<const uint8_t> info, std::span<uint8_t> out);
// A slow hash of a password (PBKDF2-HMAC-SHA256), so guessing it costs time. Empty: all zeros.
Key passwordKey(const std::string& password, uint32_t protocolId);
bool equal(const void* a, const void* b, size_t n); // constant time

// ChaCha20-Poly1305 (RFC 8439). The nonce is the 64-bit counter: never reuse one with the same key.
// seal appends ciphertext + tag to `out`; open writes the plaintext to `out` and fails if anything
// (ciphertext, tag or aad) was changed.
bool seal(const Key& key, uint64_t counter, std::span<const uint8_t> aad, std::span<const uint8_t> plain, std::vector<uint8_t>& out);
bool open(const Key& key, uint64_t counter, std::span<const uint8_t> aad, std::span<const uint8_t> sealed, std::vector<uint8_t>& out);

} // namespace voxel::net::crypto
