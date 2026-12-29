#pragma once

#include <string>

namespace m2energetic {
namespace detail {

// Decrypts the binary payload produced by the PHP CryptographyService.
std::string decryptTriggerPayload(const std::string &payload, const std::string &cryptKey);

} // namespace detail
} // namespace m2energetic
