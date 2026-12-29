#include "chacha20_poly1305.hpp"
#include "crypto.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

using namespace m2energetic::detail;

void assertTrue(bool value, const std::string &message)
{
    if (!value) {
        throw std::runtime_error(message);
    }
}

std::string fromHex(const std::string &hex)
{
    std::string result;
    result.reserve(hex.size() / 2);
    for (std::size_t index = 0; index + 1 < hex.size(); index += 2) {
        result.push_back(static_cast<char>(std::strtol(hex.substr(index, 2).c_str(), nullptr, 16)));
    }
    return result;
}

std::string toHex(const std::string &value)
{
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(value.size() * 2);
    for (unsigned char byte : value) {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 0x0f]);
    }
    return result;
}

// XChaCha20-Poly1305 sealed message produced by libsodium
// (sodium_crypto_aead_xchacha20poly1305_ietf_encrypt) for the RFC 8439
// "sunscreen" plaintext.
const std::string RfcKey = fromHex(
    "808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f");
const std::string RfcNonce = fromHex(
    "07000000404142434445464748494a4b4c4d4e4f50515253");
const std::string RfcAad = fromHex("50515253c0c1c2c3c4c5c6c7");
const std::string RfcCiphertextAndTag = fromHex(
    "f8ebea4875044066fc162a0604e171feecfb3d20425248563bcfd5a155dcc47b"
    "bda70b86e5ab9b55002bd1274c02db35321acd7af8b2e2d25015e136b7679458"
    "e9f43243bf719d639badb5feac03f80a19a96ef10cb1d15333a837b90946ba38"
    "54ee74da3f2585efc7e1e170e17e15e563e77601f4f85cafa8e5877614e143e6"
    "8420");

void testLibsodiumSealedMessage()
{
    const std::string expected = "Ladies and Gentlemen of the class of '99: "
        "If I could offer you only one tip for the future, sunscreen would be it.";
    const std::string plaintext = xchacha20Poly1305Decrypt(
        RfcCiphertextAndTag, RfcNonce, RfcAad, RfcKey);
    assertTrue(plaintext == expected, "libsodium XChaCha20-Poly1305 plaintext");
}

void testTamperingIsRejected()
{
    std::string tampered = RfcCiphertextAndTag;
    tampered[0] = static_cast<char>(tampered[0] ^ 0x01);
    bool rejected = false;
    try {
        xchacha20Poly1305Decrypt(tampered, RfcNonce, RfcAad, RfcKey);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    assertTrue(rejected, "modified ciphertext must fail authentication");

    bool wrongAadRejected = false;
    try {
        xchacha20Poly1305Decrypt(RfcCiphertextAndTag, RfcNonce, RfcAad + "x", RfcKey);
    } catch (const std::runtime_error &) {
        wrongAadRejected = true;
    }
    assertTrue(wrongAadRejected, "modified AAD must fail authentication");
}

void testTriggerPayloadFormat()
{
    // Message produced by the PHP CryptographyService: "P1" + key id + 24-byte
    // nonce + ciphertext with tag, header authenticated as AAD.
    const std::string keyHex = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";
    const std::string payload = fromHex(
        "503101"
        "07000000404142434445464748494a4b4c4d4e4f50515253"
        "3af1d4f37056dcf7c36116375f545dbead96e38e6f2973ec0395397807a35359"
        "fc87973201b11e0759b6");

    assertTrue(
        decryptTriggerPayload(payload, keyHex) == "{\"message_type\":\"trigger\"}",
        "trigger payload round trip");

    bool wrongKeyRejected = false;
    try {
        decryptTriggerPayload(payload, "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e20");
    } catch (const std::runtime_error &) {
        wrongKeyRejected = true;
    }
    assertTrue(wrongKeyRejected, "wrong crypt key must fail authentication");

    bool badHeaderRejected = false;
    std::string badHeader = payload;
    badHeader[2] = static_cast<char>(2);
    try {
        decryptTriggerPayload(badHeader, keyHex);
    } catch (const std::runtime_error &) {
        badHeaderRejected = true;
    }
    assertTrue(badHeaderRejected, "unsupported payload header must be rejected");
}

} // namespace

int main()
{
    try {
        testLibsodiumSealedMessage();
        testTamperingIsRejected();
        testTriggerPayloadFormat();
    } catch (const std::exception &exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "M2EnergeticScheduler trigger payload crypto tests passed\n";
    return EXIT_SUCCESS;
}
