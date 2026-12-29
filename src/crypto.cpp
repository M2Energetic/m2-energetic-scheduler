#include "crypto.hpp"

#include "chacha20_poly1305.hpp"

#include <stdexcept>
#include <string>
#include <vector>

namespace m2energetic {
namespace detail {
namespace {

constexpr std::size_t HeaderSize = 3;
constexpr std::size_t NonceSize = 24;
constexpr std::size_t TagSize = 16;

std::vector<unsigned char> decodeHexKey(const std::string &value)
{
    if (value.size() != 64) {
        throw std::runtime_error("invalid crypt key length: expected 32 bytes");
    }
    std::vector<unsigned char> key;
    key.reserve(32);
    for (std::size_t index = 0; index < value.size(); index += 2) {
        const auto nibble = [](char character) -> int {
            if (character >= '0' && character <= '9') return character - '0';
            if (character >= 'a' && character <= 'f') return character - 'a' + 10;
            if (character >= 'A' && character <= 'F') return character - 'A' + 10;
            return -1;
        };
        const int high = nibble(value[index]);
        const int low = nibble(value[index + 1]);
        if (high < 0 || low < 0) {
            throw std::runtime_error("invalid crypt key, expected hex encoded sha256");
        }
        key.push_back(static_cast<unsigned char>((high << 4) | low));
    }
    return key;
}

std::string decrypt(const std::string &payload, const std::vector<unsigned char> &key)
{
    if (payload.size() < HeaderSize + NonceSize + TagSize) {
        throw std::runtime_error("encrypted payload too short");
    }
    if (payload[0] != 'P' || payload[1] != '1' || payload[2] != 1) {
        throw std::runtime_error("unsupported encrypted payload header");
    }

    const std::string header = payload.substr(0, HeaderSize);
    const std::string nonce = payload.substr(HeaderSize, NonceSize);
    const std::string ciphertextAndTag = payload.substr(HeaderSize + NonceSize);
    const std::string rawKey(reinterpret_cast<const char *>(key.data()), key.size());

    return xchacha20Poly1305Decrypt(ciphertextAndTag, nonce, header, rawKey);
}

} // namespace

std::string decryptTriggerPayload(const std::string &payload, const std::string &cryptKey)
{
    if (payload.empty()) {
        throw std::runtime_error("encrypted payload required");
    }
    return decrypt(payload, decodeHexKey(cryptKey));
}

} // namespace detail
} // namespace m2energetic
