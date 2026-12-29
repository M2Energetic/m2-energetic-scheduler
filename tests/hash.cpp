#include "hash.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace m2energetic::detail;

void assertTrue(bool value, const std::string &message)
{
    if (!value) {
        throw std::runtime_error(message);
    }
}

void testKnownHashes()
{
    assertTrue(hashStringHex("", "xxh3") == "2d06800538d394c2", "xxh3 empty");
    assertTrue(hashStringHex("abc", "xxh3") == "78af5f94892f3950", "xxh3 abc");
    assertTrue(hashStringHex("abc", "md5") == "900150983cd24fb0d6963f7d28e17f72", "md5 abc");
    assertTrue(sha256Hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256 abc");
    const std::vector<std::pair<std::size_t, std::string>> vectors = {
        {0, "2d06800538d394c2"}, {1, "e6c632b61e964e1f"}, {2, "369242a646a19333"},
        {3, "e4ba3228795dc9ef"}, {4, "4b134ec1c5393727"}, {8, "c9dbc05573cd5d9a"},
        {9, "e2137e26d8eed2c4"}, {16, "13ba5039476cd10a"}, {17, "39127b6816c5f92a"},
        {32, "dbb6341d93939622"}, {64, "2dddcef07d26ee8c"}, {128, "7a22200aadc3d36c"},
        {129, "1586e7ed07cba75b"}, {240, "993c46d96a01b5c6"}, {241, "f6cfef5c5aca1930"},
        {512, "4659a548a9cc8db1"}, {1024, "4a5d6b09a9587a1c"}, {1025, "d46a63acfb8da1ea"},
        {5000, "86bab6aca5d8f5e9"},
    };
    for (const auto &entry : vectors) {
        assertTrue(
            hashStringHex(std::string(entry.first, 'a'), "xxh3") == entry.second,
            "xxh3 vector at " + std::to_string(entry.first));
    }
}

void testAlgorithmNormalization()
{
    assertTrue(normalizeCacheHashAlgorithm("") == "md5", "default algorithm");
    assertTrue(normalizeCacheHashAlgorithm(" XXH3 ") == "xxh3", "algorithm trimming");
    bool failed = false;
    try {
        normalizeCacheHashAlgorithm("sha1");
    } catch (const std::runtime_error &) {
        failed = true;
    }
    assertTrue(failed, "unsupported algorithm must fail");
}

} // namespace

int main()
{
    try {
        testKnownHashes();
        testAlgorithmNormalization();
    } catch (const std::exception &exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "M2EnergeticScheduler hash tests passed\n";
    return EXIT_SUCCESS;
}
