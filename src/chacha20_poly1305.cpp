#include "chacha20_poly1305.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace m2energetic {
namespace detail {
namespace {

constexpr std::size_t KeySize = 32;
constexpr std::size_t NonceSize = 24;
constexpr std::size_t TagSize = 16;
constexpr std::size_t BlockSize = 64;

std::uint32_t loadLe32(const unsigned char *data)
{
    return static_cast<std::uint32_t>(data[0])
        | (static_cast<std::uint32_t>(data[1]) << 8)
        | (static_cast<std::uint32_t>(data[2]) << 16)
        | (static_cast<std::uint32_t>(data[3]) << 24);
}

void storeLe32(unsigned char *data, std::uint32_t value)
{
    data[0] = static_cast<unsigned char>(value & 0xff);
    data[1] = static_cast<unsigned char>((value >> 8) & 0xff);
    data[2] = static_cast<unsigned char>((value >> 16) & 0xff);
    data[3] = static_cast<unsigned char>((value >> 24) & 0xff);
}

void storeLe64(unsigned char *data, std::uint64_t value)
{
    for (int index = 0; index < 8; ++index) {
        data[index] = static_cast<unsigned char>((value >> (index * 8)) & 0xff);
    }
}

std::uint32_t rotateLeft(std::uint32_t value, int shift)
{
    return (value << shift) | (value >> (32 - shift));
}

void quarterRound(std::uint32_t *state, int a, int b, int c, int d)
{
    state[a] += state[b];
    state[d] = rotateLeft(state[d] ^ state[a], 16);
    state[c] += state[d];
    state[b] = rotateLeft(state[b] ^ state[c], 12);
    state[a] += state[b];
    state[d] = rotateLeft(state[d] ^ state[a], 8);
    state[c] += state[d];
    state[b] = rotateLeft(state[b] ^ state[c], 7);
}

void chacha20Rounds(std::uint32_t *state)
{
    for (int round = 0; round < 10; ++round) {
        quarterRound(state, 0, 4, 8, 12);
        quarterRound(state, 1, 5, 9, 13);
        quarterRound(state, 2, 6, 10, 14);
        quarterRound(state, 3, 7, 11, 15);
        quarterRound(state, 0, 5, 10, 15);
        quarterRound(state, 1, 6, 11, 12);
        quarterRound(state, 2, 7, 8, 13);
        quarterRound(state, 3, 4, 9, 14);
    }
}

// IETF ChaCha20 layout: constants(4) | key(8) | counter(1) | nonce(3).
void initializeChachaState(std::uint32_t *state, const unsigned char *key, const unsigned char *nonce)
{
    state[0] = 0x61707865U;
    state[1] = 0x3320646eU;
    state[2] = 0x79622d32U;
    state[3] = 0x6b206574U;
    for (int index = 0; index < 8; ++index) {
        state[4 + index] = loadLe32(key + index * 4);
    }
    state[12] = 0;
    for (int index = 0; index < 3; ++index) {
        state[13 + index] = loadLe32(nonce + index * 4);
    }
}

// HChaCha20 uses the ChaCha state layout with the 16-byte nonce in the last
// four words instead of the counter and the 12-byte nonce.
void initializeHchachaState(std::uint32_t *state, const unsigned char *key, const unsigned char *nonce)
{
    state[0] = 0x61707865U;
    state[1] = 0x3320646eU;
    state[2] = 0x79622d32U;
    state[3] = 0x6b206574U;
    for (int index = 0; index < 8; ++index) {
        state[4 + index] = loadLe32(key + index * 4);
    }
    for (int index = 0; index < 4; ++index) {
        state[12 + index] = loadLe32(nonce + index * 4);
    }
}

// HChaCha20: derives a 32-byte subkey from the key and the first 16 nonce bytes.
std::string hchacha20(const unsigned char *key, const unsigned char *nonce)
{
    std::uint32_t state[16];
    initializeHchachaState(state, key, nonce);
    chacha20Rounds(state);
    std::string subkey(KeySize, '\0');
    for (int index = 0; index < 4; ++index) {
        storeLe32(reinterpret_cast<unsigned char *>(&subkey[index * 4]), state[index]);
        storeLe32(reinterpret_cast<unsigned char *>(&subkey[16 + index * 4]), state[12 + index]);
    }
    return subkey;
}

std::string chacha20Xor(
    const unsigned char *key,
    std::uint32_t initialCounter,
    const unsigned char *nonce,
    const std::string &input)
{
    std::uint32_t baseState[16];
    initializeChachaState(baseState, key, nonce);
    baseState[12] = initialCounter;

    std::string output(input.size(), '\0');
    std::size_t offset = 0;
    while (offset < input.size()) {
        std::uint32_t state[16];
        std::memcpy(state, baseState, sizeof(state));
        chacha20Rounds(state);
        for (int index = 0; index < 16; ++index) {
            state[index] += baseState[index];
        }

        unsigned char block[BlockSize];
        for (int index = 0; index < 16; ++index) {
            storeLe32(block + index * 4, state[index]);
        }
        const std::size_t chunk = std::min(BlockSize, input.size() - offset);
        for (std::size_t index = 0; index < chunk; ++index) {
            output[offset + index] = static_cast<char>(
                static_cast<unsigned char>(input[offset + index]) ^ block[index]);
        }
        offset += chunk;
        ++baseState[12];
    }
    return output;
}

// Poly1305 one-time authenticator over the RFC 8439 padded AAD/ciphertext layout.
std::string poly1305(const unsigned char *key, const std::string &message)
{
    const std::uint32_t r0 = (loadLe32(key) & 0x0fffffffU);
    const std::uint32_t r1 = (loadLe32(key + 4) & 0x0ffffffcU);
    const std::uint32_t r2 = (loadLe32(key + 8) & 0x0ffffffcU);
    const std::uint32_t r3 = (loadLe32(key + 12) & 0x0ffffffcU);

    // 26-bit limb representation of r and accumulator.
    const std::uint64_t r[5] = {
        static_cast<std::uint64_t>(r0) & 0x3ffffffU,
        ((static_cast<std::uint64_t>(r0) >> 26) | (static_cast<std::uint64_t>(r1) << 6)) & 0x3ffffffU,
        ((static_cast<std::uint64_t>(r1) >> 20) | (static_cast<std::uint64_t>(r2) << 12)) & 0x3ffffffU,
        ((static_cast<std::uint64_t>(r2) >> 14) | (static_cast<std::uint64_t>(r3) << 18)) & 0x3ffffffU,
        (static_cast<std::uint64_t>(r3) >> 8) & 0x3ffffffU,
    };
    std::uint64_t h[5] = {0, 0, 0, 0, 0};

    const std::size_t fullBlocks = message.size() / 16;
    for (std::size_t blockIndex = 0; blockIndex <= fullBlocks; ++blockIndex) {
        const std::size_t offset = blockIndex * 16;
        const std::size_t remaining = message.size() - offset;
        if (remaining == 0 && blockIndex == fullBlocks) {
            break;
        }
        const std::size_t blockSize = std::min<std::size_t>(16, remaining);
        unsigned char block[17] = {0};
        if (blockSize > 0) {
            std::memcpy(block, message.data() + offset, blockSize);
        }
        block[blockSize] = 1;

        const std::uint64_t blockValue0 = loadLe32(block);
        const std::uint64_t blockValue1 = loadLe32(block + 4);
        const std::uint64_t blockValue2 = loadLe32(block + 8);
        const std::uint64_t blockValue3 = loadLe32(block + 12);

        h[0] += blockValue0 & 0x3ffffffU;
        h[1] += ((blockValue0 >> 26) | (blockValue1 << 6)) & 0x3ffffffU;
        h[2] += ((blockValue1 >> 20) | (blockValue2 << 12)) & 0x3ffffffU;
        h[3] += ((blockValue2 >> 14) | (blockValue3 << 18)) & 0x3ffffffU;
        h[4] += (blockValue3 >> 8) | (static_cast<std::uint64_t>(block[16]) << 24);

        const std::uint64_t s1 = r[1] * 5;
        const std::uint64_t s2 = r[2] * 5;
        const std::uint64_t s3 = r[3] * 5;
        const std::uint64_t s4 = r[4] * 5;

        std::uint64_t d0 = h[0] * r[0] + h[1] * s4 + h[2] * s3 + h[3] * s2 + h[4] * s1;
        std::uint64_t d1 = h[0] * r[1] + h[1] * r[0] + h[2] * s4 + h[3] * s3 + h[4] * s2;
        std::uint64_t d2 = h[0] * r[2] + h[1] * r[1] + h[2] * r[0] + h[3] * s4 + h[4] * s3;
        std::uint64_t d3 = h[0] * r[3] + h[1] * r[2] + h[2] * r[1] + h[3] * r[0] + h[4] * s4;
        std::uint64_t d4 = h[0] * r[4] + h[1] * r[3] + h[2] * r[2] + h[3] * r[1] + h[4] * r[0];

        std::uint64_t carry = d0 >> 26;
        h[0] = d0 & 0x3ffffffU;
        d1 += carry;
        carry = d1 >> 26;
        h[1] = d1 & 0x3ffffffU;
        d2 += carry;
        carry = d2 >> 26;
        h[2] = d2 & 0x3ffffffU;
        d3 += carry;
        carry = d3 >> 26;
        h[3] = d3 & 0x3ffffffU;
        d4 += carry;
        carry = d4 >> 26;
        h[4] = d4 & 0x3ffffffU;
        h[0] += carry * 5;
        carry = h[0] >> 26;
        h[0] &= 0x3ffffffU;
        h[1] += carry;
    }

    // Final carry propagation and reduction modulo 2^130 - 5.
    std::uint64_t carry = h[1] >> 26;
    h[1] &= 0x3ffffffU;
    h[2] += carry;
    carry = h[2] >> 26;
    h[2] &= 0x3ffffffU;
    h[3] += carry;
    carry = h[3] >> 26;
    h[3] &= 0x3ffffffU;
    h[4] += carry;
    carry = h[4] >> 26;
    h[4] &= 0x3ffffffU;
    h[0] += carry * 5;
    carry = h[0] >> 26;
    h[0] &= 0x3ffffffU;
    h[1] += carry;

    std::uint64_t g[5];
    g[0] = h[0] + 5;
    carry = g[0] >> 26;
    g[0] &= 0x3ffffffU;
    g[1] = h[1] + carry;
    carry = g[1] >> 26;
    g[1] &= 0x3ffffffU;
    g[2] = h[2] + carry;
    carry = g[2] >> 26;
    g[2] &= 0x3ffffffU;
    g[3] = h[3] + carry;
    carry = g[3] >> 26;
    g[3] &= 0x3ffffffU;
    g[4] = h[4] + carry - (1ULL << 26);

    const std::uint64_t mask = (g[4] >> 63) - 1;
    for (int index = 0; index < 5; ++index) {
        h[index] = (h[index] & ~mask) | (g[index] & mask);
    }

    // Combine limbs into a 128-bit value (truncated to 32-bit words) and add
    // the encrypted nonce.
    std::uint64_t h0 = (h[0] | (h[1] << 26)) & 0xffffffffULL;
    std::uint64_t h1 = ((h[1] >> 6) | (h[2] << 20)) & 0xffffffffULL;
    std::uint64_t h2 = ((h[2] >> 12) | (h[3] << 14)) & 0xffffffffULL;
    std::uint64_t h3 = ((h[3] >> 18) | (h[4] << 8)) & 0xffffffffULL;

    std::uint64_t f0 = loadLe32(key + 16);
    std::uint64_t f1 = loadLe32(key + 20);
    std::uint64_t f2 = loadLe32(key + 24);
    std::uint64_t f3 = loadLe32(key + 28);

    h0 += f0;
    std::uint64_t sumCarry = h0 >> 32;
    h0 &= 0xffffffffU;
    h1 += f1 + sumCarry;
    sumCarry = h1 >> 32;
    h1 &= 0xffffffffU;
    h2 += f2 + sumCarry;
    sumCarry = h2 >> 32;
    h2 &= 0xffffffffU;
    h3 += f3 + sumCarry;
    h3 &= 0xffffffffU;

    std::string tag(TagSize, '\0');
    storeLe32(reinterpret_cast<unsigned char *>(&tag[0]), static_cast<std::uint32_t>(h0));
    storeLe32(reinterpret_cast<unsigned char *>(&tag[4]), static_cast<std::uint32_t>(h1));
    storeLe32(reinterpret_cast<unsigned char *>(&tag[8]), static_cast<std::uint32_t>(h2));
    storeLe32(reinterpret_cast<unsigned char *>(&tag[12]), static_cast<std::uint32_t>(h3));
    return tag;
}

std::string padToBlock(const std::string &value)
{
    const std::size_t remainder = value.size() % 16;
    if (remainder == 0) {
        return value;
    }
    return value + std::string(16 - remainder, '\0');
}

bool constantTimeEquals(const std::string &left, const std::string &right)
{
    if (left.size() != right.size()) {
        return false;
    }
    unsigned char difference = 0;
    for (std::size_t index = 0; index < left.size(); ++index) {
        difference |= static_cast<unsigned char>(left[index] ^ right[index]);
    }
    return difference == 0;
}

} // namespace

std::string xchacha20Poly1305Decrypt(
    const std::string &ciphertextAndTag,
    const std::string &nonce,
    const std::string &aad,
    const std::string &key)
{
    if (key.size() != KeySize) {
        throw std::runtime_error("XChaCha20-Poly1305 key must be 32 bytes");
    }
    if (nonce.size() != NonceSize) {
        throw std::runtime_error("XChaCha20-Poly1305 nonce must be 24 bytes");
    }
    if (ciphertextAndTag.size() < TagSize) {
        throw std::runtime_error("XChaCha20-Poly1305 ciphertext is too short");
    }

    const std::string subkey = hchacha20(
        reinterpret_cast<const unsigned char *>(key.data()),
        reinterpret_cast<const unsigned char *>(nonce.data()));
    const std::string chachaNonce = std::string(4, '\0') + nonce.substr(16, 8);

    // Poly1305 key is the first 32 bytes of ChaCha20 block with counter 0.
    const std::string polyKey = chacha20Xor(
        reinterpret_cast<const unsigned char *>(subkey.data()),
        0,
        reinterpret_cast<const unsigned char *>(chachaNonce.data()),
        std::string(32, '\0'));

    const std::string ciphertext = ciphertextAndTag.substr(0, ciphertextAndTag.size() - TagSize);
    const std::string providedTag = ciphertextAndTag.substr(ciphertextAndTag.size() - TagSize);

    std::string macData = padToBlock(aad) + padToBlock(ciphertext);
    unsigned char lengths[16];
    storeLe64(lengths, static_cast<std::uint64_t>(aad.size()));
    storeLe64(lengths + 8, static_cast<std::uint64_t>(ciphertext.size()));
    macData.append(reinterpret_cast<const char *>(lengths), sizeof(lengths));

    const std::string expectedTag = poly1305(
        reinterpret_cast<const unsigned char *>(polyKey.data()),
        macData);
    if (!constantTimeEquals(expectedTag, providedTag)) {
        throw std::runtime_error("failed to decrypt trigger payload");
    }

    return chacha20Xor(
        reinterpret_cast<const unsigned char *>(subkey.data()),
        1,
        reinterpret_cast<const unsigned char *>(chachaNonce.data()),
        ciphertext);
}

} // namespace detail
} // namespace m2energetic
