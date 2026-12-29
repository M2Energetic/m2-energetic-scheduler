#include "php_session_data.hpp"

#include <zlib.h>

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void assertTrue(bool value, const std::string &message)
{
    if (!value) {
        throw std::runtime_error(message);
    }
}

std::string phpString(const std::string &value)
{
    return "s:" + std::to_string(value.size()) + ":\"" + value + "\";";
}

void testSessionNamespaceParsing()
{
    const std::string customer = "a:4:{"
        + phpString("customer_id") + "i:42;"
        + phpString("customer_group_id") + "i:3;"
        + phpString("customer_email") + phpString("a@b.test")
        + phpString("is_customer_emulated") + "b:0;}";
    const std::string session = "core|N;customer_base|" + customer + "other|a:1:{i:0;N;}";

    const m2energetic::detail::PhpSessionNamespaces namespaces =
        m2energetic::detail::parsePhpSessionNamespaces(session);
    assertTrue(namespaces.size() == 3, "all top-level PHP session namespaces must be parsed");
    assertTrue(namespaces.at("core") == "N;", "null session values must be retained");

    const auto values = m2energetic::detail::parseCustomerSessionNamespace(namespaces.at("customer_base"));
    assertTrue(values.at("customer_id").type == 'i', "customer ID scalar type must be retained");
    assertTrue(values.at("customer_id").value == std::optional<std::string>("42"), "customer ID value must be parsed");
    assertTrue(values.at("customer_group_id").value == std::optional<std::string>("3"), "customer group must be parsed");
    assertTrue(values.at("customer_email").value == std::optional<std::string>("a@b.test"), "customer email must be parsed");
    assertTrue(values.at("is_customer_emulated").value == std::optional<std::string>("0"), "emulation flag must be parsed");
}

void testMalformedSessionFailsClosed()
{
    bool missingSeparatorRejected = false;
    try {
        m2energetic::detail::parsePhpSessionNamespaces("broken session value");
    } catch (const std::runtime_error &) {
        missingSeparatorRejected = true;
    }
    assertTrue(missingSeparatorRejected, "malformed PHP session data must be rejected");

    bool malformedValueRejected = false;
    try {
        m2energetic::detail::parsePhpSessionNamespaces("customer_base|a:1:{s:4:\"name\";s:10:\"short\";}");
    } catch (const std::runtime_error &) {
        malformedValueRejected = true;
    }
    assertTrue(malformedValueRejected, "truncated serialized values must be rejected");
}

void testRedisSessionDecompressionAndCookiePriority()
{
    const std::string phpData = "customer_base|a:0:{}";
    uLongf compressedLength = compressBound(static_cast<uLong>(phpData.size()));
    std::string compressed(compressedLength, '\0');
    const int compressionStatus = compress2(
        reinterpret_cast<Bytef *>(&compressed[0]),
        &compressedLength,
        reinterpret_cast<const Bytef *>(phpData.data()),
        static_cast<uLong>(phpData.size()),
        Z_BEST_SPEED);
    if (compressionStatus != Z_OK) {
        throw std::runtime_error("could not create compressed session fixture");
    }
    compressed.resize(compressedLength);

    const std::string decoded = m2energetic::detail::decodePhpSessionData(":gz:" + compressed);
    assertTrue(decoded == phpData, "Redis session zlib payload must be decoded");

    const auto sessionId = m2energetic::detail::phpSessionIdFromCookieHeader(
        "frontend=fedcba9876543210; PHPSESSID=0123456789abcdef");
    assertTrue(
        sessionId == std::optional<std::string>("0123456789abcdef"),
        "PHPSESSID must take precedence over the legacy frontend cookie");
    assertTrue(
        m2energetic::detail::isSafePhpSessionId(*sessionId),
        "cookie session ID must satisfy the Magento session ID constraint");
    assertTrue(
        !m2energetic::detail::isSafePhpSessionId("../unsafe"),
        "unsafe session IDs must be rejected");
}

} // namespace

int main()
{
    try {
        testSessionNamespaceParsing();
        testMalformedSessionFailsClosed();
        testRedisSessionDecompressionAndCookiePriority();
    } catch (const std::exception &exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }

    std::cout << "M2EnergeticScheduler PHP session parser tests passed\n";
    return EXIT_SUCCESS;
}
