#pragma once

#include <string>

namespace m2energetic {
namespace detail {

// Decrypts an XChaCha20-Poly1305 sealed message (RFC 8439 construction with
// HChaCha20 subkey derivation). `ciphertextAndTag` is ciphertext followed by
// the 16-byte authentication tag, `nonce` is 24 bytes, `key` is 32 bytes.
// Throws std::runtime_error when the tag does not authenticate.
std::string xchacha20Poly1305Decrypt(
    const std::string &ciphertextAndTag,
    const std::string &nonce,
    const std::string &aad,
    const std::string &key);

} // namespace detail
} // namespace m2energetic
