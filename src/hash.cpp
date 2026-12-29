#include "hash.hpp"

#include "text.hpp"

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace m2energetic {
namespace detail {
namespace {

using Xxh3Hash = unsigned long long (*)(const void *, std::size_t);

std::string lowercaseHex(const unsigned char *bytes, std::size_t size)
{
    static const char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(size * 2);
    for (std::size_t index = 0; index < size; ++index) {
        result.push_back(hex[(bytes[index] >> 4) & 0x0f]);
        result.push_back(hex[bytes[index] & 0x0f]);
    }
    return result;
}

} // namespace

std::string normalizeCacheHashAlgorithm(const std::string &value)
{
    std::string normalized = trim(value);
    std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    if (normalized.empty()) {
        return "md5";
    }
    if (normalized == "md5" || normalized == "xxh3") {
        return normalized;
    }
    throw std::runtime_error("unsupported cache hash algorithm \"" + value + "\"");
}


std::string sha256Hex(const std::string &value)
{
    static const unsigned int constants[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    };
    const auto rotateRight = [](unsigned int value, unsigned int count) {
        return (value >> count) | (value << (32 - count));
    };
    std::string padded = value;
    padded.push_back(static_cast<char>(0x80));
    while ((padded.size() % 64) != 56) padded.push_back('\0');
    const unsigned long long bitLength = static_cast<unsigned long long>(value.size()) * 8;
    for (int shift = 56; shift >= 0; shift -= 8) {
        padded.push_back(static_cast<char>((bitLength >> shift) & 0xff));
    }
    unsigned int state[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };
    for (std::size_t chunk = 0; chunk < padded.size(); chunk += 64) {
        unsigned int words[64];
        for (int index = 0; index < 16; ++index) {
            const unsigned char *p = reinterpret_cast<const unsigned char *>(padded.data() + chunk + index * 4);
            words[index] = (static_cast<unsigned int>(p[0]) << 24)
                | (static_cast<unsigned int>(p[1]) << 16)
                | (static_cast<unsigned int>(p[2]) << 8)
                | static_cast<unsigned int>(p[3]);
        }
        for (int index = 16; index < 64; ++index) {
            const unsigned int s0 = rotateRight(words[index - 15], 7) ^ rotateRight(words[index - 15], 18) ^ (words[index - 15] >> 3);
            const unsigned int s1 = rotateRight(words[index - 2], 17) ^ rotateRight(words[index - 2], 19) ^ (words[index - 2] >> 10);
            words[index] = words[index - 16] + s0 + words[index - 7] + s1;
        }
        unsigned int a = state[0], b = state[1], c = state[2], d = state[3];
        unsigned int e = state[4], f = state[5], g = state[6], h = state[7];
        for (int index = 0; index < 64; ++index) {
            const unsigned int s1 = rotateRight(e, 6) ^ rotateRight(e, 11) ^ rotateRight(e, 25);
            const unsigned int ch = (e & f) ^ (~e & g);
            const unsigned int temp1 = h + s1 + ch + constants[index] + words[index];
            const unsigned int s0 = rotateRight(a, 2) ^ rotateRight(a, 13) ^ rotateRight(a, 22);
            const unsigned int maj = (a & b) ^ (a & c) ^ (b & c);
            const unsigned int temp2 = s0 + maj;
            h = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        state[0] += a; state[1] += b; state[2] += c; state[3] += d;
        state[4] += e; state[5] += f; state[6] += g; state[7] += h;
    }
    unsigned char digest[32];
    for (int index = 0; index < 8; ++index) {
        digest[index * 4] = static_cast<unsigned char>((state[index] >> 24) & 0xff);
        digest[index * 4 + 1] = static_cast<unsigned char>((state[index] >> 16) & 0xff);
        digest[index * 4 + 2] = static_cast<unsigned char>((state[index] >> 8) & 0xff);
        digest[index * 4 + 3] = static_cast<unsigned char>(state[index] & 0xff);
    }
    return lowercaseHex(digest, 32);
}

namespace {

const unsigned char Xxh3Secret[192] = {
    0xb8, 0xfe, 0x6c, 0x39, 0x23, 0xa4, 0x4b, 0xbe, 0x7c, 0x01, 0x81, 0x2c, 0xf7, 0x21, 0xad, 0x1c,
    0xde, 0xd4, 0x6d, 0xe9, 0x83, 0x90, 0x97, 0xdb, 0x72, 0x40, 0xa4, 0xa4, 0xb7, 0xb3, 0x67, 0x1f,
    0xcb, 0x79, 0xe6, 0x4e, 0xcc, 0xc0, 0xe5, 0x78, 0x82, 0x5a, 0xd0, 0x7d, 0xcc, 0xff, 0x72, 0x21,
    0xb8, 0x08, 0x46, 0x74, 0xf7, 0x43, 0x24, 0x8e, 0xe0, 0x35, 0x90, 0xe6, 0x81, 0x3a, 0x26, 0x4c,
    0x3c, 0x28, 0x52, 0xbb, 0x91, 0xc3, 0x00, 0xcb, 0x88, 0xd0, 0x65, 0x8b, 0x1b, 0x53, 0x2e, 0xa3,
    0x71, 0x64, 0x48, 0x97, 0xa2, 0x0d, 0xf9, 0x4e, 0x38, 0x19, 0xef, 0x46, 0xa9, 0xde, 0xac, 0xd8,
    0xa8, 0xfa, 0x76, 0x3f, 0xe3, 0x9c, 0x34, 0x3f, 0xf9, 0xdc, 0xbb, 0xc7, 0xc7, 0x0b, 0x4f, 0x1d,
    0x8a, 0x51, 0xe0, 0x4b, 0xcd, 0xb4, 0x59, 0x31, 0xc8, 0x9f, 0x7e, 0xc9, 0xd9, 0x78, 0x73, 0x64,
    0xea, 0xc5, 0xac, 0x83, 0x34, 0xd3, 0xeb, 0xc3, 0xc5, 0x81, 0xa0, 0xff, 0xfa, 0x13, 0x63, 0xeb,
    0x17, 0x0d, 0xdd, 0x51, 0xb7, 0xf0, 0xda, 0x49, 0xd3, 0x16, 0x55, 0x26, 0x29, 0xd4, 0x68, 0x9e,
    0x2b, 0x16, 0xbe, 0x58, 0x7d, 0x47, 0xa1, 0xfc, 0x8f, 0xf8, 0xb8, 0xd1, 0x7a, 0xd0, 0x31, 0xce,
    0x45, 0xcb, 0x3a, 0x8f, 0x95, 0x16, 0x04, 0x28, 0xaf, 0xd7, 0xfb, 0xca, 0xbb, 0x4b, 0x40, 0x7e,
};
constexpr unsigned long long Xxh3P1 = 11400714785074694791ULL;
constexpr unsigned long long Xxh3P2 = 14029467366897019727ULL;
constexpr unsigned long long Xxh3P3 = 1609587929392839161ULL;
constexpr unsigned long long Xxh3P4 = 9650029242287828579ULL;
constexpr unsigned long long Xxh3P5 = 2870177450012600261ULL;

unsigned long long readLe64(const unsigned char *p)
{
    unsigned long long value = 0;
    for (int i = 0; i < 8; ++i) value |= static_cast<unsigned long long>(p[i]) << (8 * i);
    return value;
}
unsigned int readLe32(const unsigned char *p)
{
    return static_cast<unsigned int>(p[0]) | (static_cast<unsigned int>(p[1]) << 8)
        | (static_cast<unsigned int>(p[2]) << 16) | (static_cast<unsigned int>(p[3]) << 24);
}
unsigned int readLe16(const unsigned char *p)
{
    return static_cast<unsigned int>(p[0]) | (static_cast<unsigned int>(p[1]) << 8);
}
unsigned long long rotl64(unsigned long long value, int count)
{
    return (value << count) | (value >> (64 - count));
}
unsigned long long mulFold64(unsigned long long left, unsigned long long right)
{
    const unsigned __int128 product = static_cast<unsigned __int128>(left) * right;
    return static_cast<unsigned long long>(product) ^ static_cast<unsigned long long>(product >> 64);
}
unsigned long long avalanche(unsigned long long value)
{
    value ^= value >> 37;
    value *= 0x165667919e3779f9ULL;
    value ^= value >> 32;
    return value;
}
unsigned long long avalancheSmall(unsigned long long value)
{
    value ^= value >> 33;
    value *= Xxh3P2;
    value ^= value >> 29;
    value *= Xxh3P3;
    value ^= value >> 32;
    return value;
}
unsigned long long rrmxmx(unsigned long long value, unsigned long long length)
{
    value ^= rotl64(value, 49) ^ rotl64(value, 24);
    value *= 0x9fb21c651e98df25ULL;
    value ^= (value >> 35) + length;
    value *= 0x9fb21c651e98df25ULL;
    value ^= value >> 28;
    return value;
}
unsigned long long xxh3Hash(const unsigned char *data, std::size_t length)
{
    const auto readSecret64 = [](std::size_t offset) {
        return readLe64(Xxh3Secret + offset);
    };
    if (length <= 16) {
        unsigned long long acc = 0;
        if (length > 8) {
            const unsigned long long low = readLe64(data) ^ (readSecret64(24) ^ readSecret64(32));
            const unsigned long long high = readLe64(data + length - 8) ^ (readSecret64(40) ^ readSecret64(48));
            const unsigned long long folded = mulFold64(low, high);
            unsigned long long reversed = low;
            reversed = ((reversed & 0x00000000ffffffffULL) << 32)
                | ((reversed & 0xffffffff00000000ULL) >> 32);
            reversed = ((reversed & 0x0000ffff0000ffffULL) << 16)
                | ((reversed & 0xffff0000ffff0000ULL) >> 16);
            reversed = ((reversed & 0x00ff00ff00ff00ffULL) << 8)
                | ((reversed & 0xff00ff00ff00ff00ULL) >> 8);
            return avalanche(static_cast<unsigned long long>(length) + reversed + high + folded);
        }
        if (length > 3) {
            const unsigned long long input64 = static_cast<unsigned long long>(readLe32(data))
                + (static_cast<unsigned long long>(readLe32(data + length - 4)) << 32);
            return rrmxmx(input64 ^ (readSecret64(8) ^ readSecret64(16)), length);
        }
        if (length == 3) {
            const unsigned long long c12 = static_cast<unsigned long long>(readLe16(data));
            const unsigned long long c3 = data[2];
            acc = (c12 << 16) + c3 + (3ULL << 8);
        } else if (length == 2) {
            const unsigned long long c12 = static_cast<unsigned long long>(readLe16(data));
            acc = ((c12 * ((1ULL << 24) + 1)) >> 8) + (2ULL << 8);
        } else if (length == 1) {
            const unsigned long long c1 = data[0];
            acc = c1 * ((1ULL << 24) + (1ULL << 16) + 1) + (1ULL << 8);
        }
        else return 0x2d06800538d394c2ULL;
        acc ^= static_cast<unsigned long long>(readLe32(Xxh3Secret)) ^ static_cast<unsigned long long>(readLe32(Xxh3Secret + 4));
        return avalancheSmall(acc);
    }
    if (length <= 128) {
        unsigned long long acc = static_cast<unsigned long long>(length) * Xxh3P1;
        if (length > 32) {
            if (length > 64) {
                if (length > 96) {
                    acc += mulFold64(readLe64(data + 6 * 8) ^ readSecret64(96), readLe64(data + 7 * 8) ^ readSecret64(104));
                    acc += mulFold64(readLe64(data + length - 8 * 8) ^ readSecret64(112), readLe64(data + length - 7 * 8) ^ readSecret64(120));
                }
                acc += mulFold64(readLe64(data + 4 * 8) ^ readSecret64(64), readLe64(data + 5 * 8) ^ readSecret64(72));
                acc += mulFold64(readLe64(data + length - 6 * 8) ^ readSecret64(80), readLe64(data + length - 5 * 8) ^ readSecret64(88));
            }
            acc += mulFold64(readLe64(data + 2 * 8) ^ readSecret64(32), readLe64(data + 3 * 8) ^ readSecret64(40));
            acc += mulFold64(readLe64(data + length - 4 * 8) ^ readSecret64(48), readLe64(data + length - 3 * 8) ^ readSecret64(56));
        }
        acc += mulFold64(readLe64(data) ^ readSecret64(0), readLe64(data + 8) ^ readSecret64(8));
        acc += mulFold64(readLe64(data + length - 16) ^ readSecret64(16), readLe64(data + length - 8) ^ readSecret64(24));
        return avalanche(acc);
    }
    if (length <= 240) {
        unsigned long long acc = static_cast<unsigned long long>(length) * Xxh3P1;
        for (int index = 0; index < 8; ++index) {
            acc += mulFold64(
                readLe64(data + index * 16) ^ readSecret64(index * 16),
                readLe64(data + index * 16 + 8) ^ readSecret64(index * 16 + 8));
        }
        acc = avalanche(acc);
        const std::size_t top = length & ~static_cast<std::size_t>(15);
        for (std::size_t offset = 8 * 16; offset < top; offset += 16) {
            acc += mulFold64(
                readLe64(data + offset) ^ readSecret64(offset - 125),
                readLe64(data + offset + 8) ^ readSecret64(offset - 117));
        }
        acc += mulFold64(
            readLe64(data + length - 16) ^ readSecret64(119),
            readLe64(data + length - 8) ^ readSecret64(127));
        return avalanche(acc);
    }
    unsigned long long acc = static_cast<unsigned long long>(length) * Xxh3P1;
    unsigned long long accs[8] = {
        3266489917ULL,
        11400714785074694791ULL,
        14029467366897019727ULL,
        1609587929392839161ULL,
        9650029242287828579ULL,
        2246822519ULL,
        2870177450012600261ULL,
        2654435761ULL,
    };
    const unsigned char *cursor = data;
    unsigned long long remaining = length;
    const auto accumulateStripe = [&](const unsigned char *block, std::size_t secretOffset) {
        const unsigned long long values[8] = {
            readLe64(block), readLe64(block + 8), readLe64(block + 16), readLe64(block + 24),
            readLe64(block + 32), readLe64(block + 40), readLe64(block + 48), readLe64(block + 56),
        };
        const unsigned long long keys[8] = {
            readSecret64(secretOffset), readSecret64(secretOffset + 8),
            readSecret64(secretOffset + 16), readSecret64(secretOffset + 24),
            readSecret64(secretOffset + 32), readSecret64(secretOffset + 40),
            readSecret64(secretOffset + 48), readSecret64(secretOffset + 56),
        };
        for (int pair = 0; pair < 4; ++pair) {
            const unsigned long long dv0 = values[pair * 2];
            const unsigned long long dv1 = values[pair * 2 + 1];
            const unsigned long long dk0 = dv0 ^ keys[pair * 2];
            const unsigned long long dk1 = dv1 ^ keys[pair * 2 + 1];
            accs[pair * 2 + 1] += dv0;
            accs[pair * 2] += (dk0 & 0xffffffffULL) * (dk0 >> 32);
            accs[pair * 2] += dv1;
            accs[pair * 2 + 1] += (dk1 & 0xffffffffULL) * (dk1 >> 32);
        }
    };
    const auto scramble = [&]() {
        static const unsigned long long keys[8] = {
            0xc3ebd33483acc5eaULL, 0xeb6313faffa081c5ULL, 0x49daf0b751dd0d17ULL, 0x9e68d429265516d3ULL,
            0xfca1477d58be162bULL, 0xce31d07ad1b8f88fULL, 0x280416958f3acb45ULL, 0x7e404bbbcafbd7afULL,
        };
        for (int index = 0; index < 8; ++index) {
            accs[index] ^= accs[index] >> 47;
            accs[index] ^= keys[index];
            accs[index] *= 2654435761ULL;
        }
    };
    while (remaining > 1024) {
        for (int stripe = 0; stripe < 16; ++stripe) {
            accumulateStripe(cursor + stripe * 64, static_cast<std::size_t>(stripe * 8));
        }
        scramble();
        cursor += 1024;
        remaining -= 1024;
    }
    for (std::size_t stripe = 0; remaining > 64; ++stripe) {
        accumulateStripe(cursor, stripe * 8);
        cursor += 64;
        remaining -= 64;
    }
    if (remaining > 0) {
        const unsigned char *last = cursor - 64 + remaining;
        static const unsigned long long lastKeys[8] = {
            0xea647378d9c97e9fULL, 0xc5c3ebd33483acc5ULL, 0x17eb6313faffa081ULL, 0xd349daf0b751dd0dULL,
            0x2b9e68d429265516ULL, 0x8ffca1477d58be16ULL, 0x45ce31d07ad1b8f8ULL, 0xaf280416958f3acbULL,
        };
        const unsigned long long values[8] = {
            readLe64(last), readLe64(last + 8), readLe64(last + 16), readLe64(last + 24),
            readLe64(last + 32), readLe64(last + 40), readLe64(last + 48), readLe64(last + 56),
        };
        for (int pair = 0; pair < 4; ++pair) {
            const unsigned long long dv0 = values[pair * 2];
            const unsigned long long dv1 = values[pair * 2 + 1];
            const unsigned long long dk0 = dv0 ^ lastKeys[pair * 2];
            const unsigned long long dk1 = dv1 ^ lastKeys[pair * 2 + 1];
            accs[pair * 2 + 1] += dv0;
            accs[pair * 2] += (dk0 & 0xffffffffULL) * (dk0 >> 32);
            accs[pair * 2] += dv1;
            accs[pair * 2 + 1] += (dk1 & 0xffffffffULL) * (dk1 >> 32);
        }
    }
    static const unsigned long long mergeKeys[8] = {
        0x6dd4de1cad21f72cULL, 0xa44072db979083e9ULL, 0xe679cb1f67b3b7a4ULL, 0xd05a8278e5c0cc4eULL,
        0x4608b82172ffcc7dULL, 0x9035e08e2443f774ULL, 0x52283c4c263a81e6ULL, 0x65d088cb00c391bbULL,
    };
    for (int pair = 0; pair < 4; ++pair) {
        acc += mulFold64(accs[pair * 2] ^ mergeKeys[pair * 2], accs[pair * 2 + 1] ^ mergeKeys[pair * 2 + 1]);
    }
    return avalanche(acc);
    static_cast<void>(acc);
    static_cast<void>(accs);
    return 0;
}

} // namespace

std::string hashStringHex(const std::string &value, const std::string &algorithm)
{
    const std::string normalized = normalizeCacheHashAlgorithm(algorithm);
    if (normalized == "md5") {
        // MD5 is implemented here so the daemon does not depend on the
        // deprecated OpenSSL MD5 API.
        static const unsigned int shifts[64] = {
            7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
            5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
            4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
            6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
        };
        static const unsigned int constants[64] = {
            0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
            0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
            0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
            0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
            0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
            0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
            0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
            0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
        };
        const std::string message = value + std::string(1, static_cast<char>(0x80));
        const std::size_t paddedSize = ((message.size() + 8 + 63) / 64) * 64;
        std::string padded = message;
        padded.append(paddedSize - message.size() - 8, '\0');
        const unsigned long long bitLength = static_cast<unsigned long long>(value.size()) * 8;
        for (int shift = 0; shift < 64; shift += 8) {
            padded.push_back(static_cast<char>((bitLength >> shift) & 0xff));
        }
        unsigned int state[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
        for (std::size_t chunk = 0; chunk < padded.size(); chunk += 64) {
            unsigned int words[16];
            for (unsigned int word = 0; word < 16; ++word) {
                const unsigned char *p = reinterpret_cast<const unsigned char *>(padded.data() + chunk + word * 4);
                words[word] = static_cast<unsigned int>(p[0])
                    | (static_cast<unsigned int>(p[1]) << 8)
                    | (static_cast<unsigned int>(p[2]) << 16)
                    | (static_cast<unsigned int>(p[3]) << 24);
            }
            unsigned int a = state[0], b = state[1], c = state[2], d = state[3];
            for (unsigned int round = 0; round < 64; ++round) {
                unsigned int f = 0;
                unsigned int g = 0;
                if (round < 16) {
                    f = (b & c) | (~b & d);
                    g = round;
                } else if (round < 32) {
                    f = (d & b) | (~d & c);
                    g = (5 * round + 1) % 16;
                } else if (round < 48) {
                    f = b ^ c ^ d;
                    g = (3 * round + 5) % 16;
                } else {
                    f = c ^ (b | ~d);
                    g = (7 * round) % 16;
                }
                const unsigned int temp = d;
                d = c;
                c = b;
                const unsigned int sum = a + f + constants[round] + words[g];
                b = b + ((sum << shifts[round]) | (sum >> (32 - shifts[round])));
                a = temp;
            }
            state[0] += a;
            state[1] += b;
            state[2] += c;
            state[3] += d;
        }
        unsigned char digest[16];
        for (unsigned int index = 0; index < 4; ++index) {
            for (unsigned int byte = 0; byte < 4; ++byte) {
                digest[index * 4 + byte] = static_cast<unsigned char>((state[index] >> (byte * 8)) & 0xff);
            }
        }
        return lowercaseHex(digest, 16);
    }

    const unsigned long long hash = xxh3Hash(reinterpret_cast<const unsigned char *>(value.data()), value.size());
    std::ostringstream output;
    output << std::nouppercase << std::hex << std::setw(16) << std::setfill('0') << hash;
    return output.str();
}

} // namespace detail
} // namespace m2energetic
