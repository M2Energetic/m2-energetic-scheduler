#include "php_session_data.hpp"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <limits>
#include <map>
#include <stdexcept>
#include <vector>

namespace m2energetic {
namespace detail {
namespace {

constexpr std::size_t MaxSerializedDepth = 128;
constexpr std::size_t MaxDecodedSessionDataSize = 64 * 1024 * 1024;

bool isWhitespace(unsigned char value)
{
    return value == ' ' || value == '\t' || value == '\n'
        || value == '\r' || value == '\v' || value == '\f';
}

std::size_t readUnsigned(
    const std::string &data,
    std::size_t offset,
    char delimiter,
    const std::string &field)
{
    if (offset >= data.size()) {
        throw std::runtime_error("missing serialized " + field);
    }
    const std::size_t end = data.find(delimiter, offset);
    if (end == std::string::npos || end == offset) {
        throw std::runtime_error("invalid serialized " + field);
    }

    std::size_t value = 0;
    const char *begin = data.data() + offset;
    const char *limit = data.data() + end;
    const auto parsed = std::from_chars(begin, limit, value);
    if (parsed.ec != std::errc() || parsed.ptr != limit) {
        throw std::runtime_error("invalid serialized " + field);
    }
    return value;
}

std::size_t scanSerializedString(const std::string &data, std::size_t offset)
{
    if (offset + 2 > data.size() || data.compare(offset, 2, "s:") != 0) {
        throw std::runtime_error("invalid serialized string header");
    }
    const std::size_t length = readUnsigned(data, offset + 2, ':', "string length");
    const std::size_t quote = offset + 2 + data.substr(offset + 2).find(':') + 1;
    if (quote >= data.size() || data[quote] != '"') {
        throw std::runtime_error("invalid serialized string opening quote");
    }
    if (length > data.size() - quote - 1) {
        throw std::runtime_error("serialized string exceeds data length");
    }
    const std::size_t terminator = quote + 1 + length;
    if (terminator + 1 >= data.size()
        || data[terminator] != '"'
        || data[terminator + 1] != ';') {
        throw std::runtime_error("invalid serialized string terminator");
    }
    return terminator + 2;
}

std::size_t scanSerializedValue(const std::string &data, std::size_t offset, std::size_t depth)
{
    if (depth > MaxSerializedDepth) {
        throw std::runtime_error("serialized session value exceeds maximum nesting depth");
    }
    if (offset >= data.size()) {
        throw std::runtime_error("unexpected end of serialized session value");
    }

    const char type = data[offset];
    if (type == 'N') {
        if (offset + 1 >= data.size() || data[offset + 1] != ';') {
            throw std::runtime_error("invalid serialized null value");
        }
        return offset + 2;
    }
    if (type == 'b' || type == 'i' || type == 'd' || type == 'R' || type == 'r') {
        if (offset + 2 >= data.size() || data[offset + 1] != ':') {
            throw std::runtime_error("invalid serialized scalar value");
        }
        const std::size_t end = data.find(';', offset + 2);
        if (end == std::string::npos) {
            throw std::runtime_error("unterminated serialized scalar value");
        }
        return end + 1;
    }
    if (type == 's') {
        return scanSerializedString(data, offset);
    }
    if (type == 'a') {
        if (offset + 2 >= data.size() || data[offset + 1] != ':') {
            throw std::runtime_error("invalid serialized array header");
        }
        const std::size_t count = readUnsigned(data, offset + 2, ':', "array count");
        const std::size_t countDelimiter = data.find(':', offset + 2);
        std::size_t cursor = countDelimiter + 1;
        if (cursor >= data.size() || data[cursor] != '{') {
            throw std::runtime_error("invalid serialized array opening brace");
        }
        ++cursor;
        if (count > data.size() / 4) {
            throw std::runtime_error("serialized array count exceeds data length");
        }
        for (std::size_t index = 0; index < count * 2; ++index) {
            cursor = scanSerializedValue(data, cursor, depth + 1);
        }
        if (cursor >= data.size() || data[cursor] != '}') {
            throw std::runtime_error("missing serialized array closing brace");
        }
        return cursor + 1;
    }
    if (type == 'O' || type == 'C') {
        if (offset + 2 >= data.size() || data[offset + 1] != ':') {
            throw std::runtime_error("invalid serialized object header");
        }
        const std::size_t classLength = readUnsigned(data, offset + 2, ':', "class name length");
        const std::size_t firstDelimiter = data.find(':', offset + 2);
        std::size_t cursor = firstDelimiter + 1;
        if (cursor >= data.size() || data[cursor] != '"') {
            throw std::runtime_error("invalid serialized class name opening quote");
        }
        ++cursor;
        if (classLength > data.size() - cursor) {
            throw std::runtime_error("serialized class name exceeds data length");
        }
        cursor += classLength;
        if (cursor + 1 >= data.size() || data[cursor] != '"' || data[cursor + 1] != ':') {
            throw std::runtime_error("invalid serialized class name terminator");
        }
        cursor += 2;

        if (type == 'C') {
            const std::size_t payloadLength = readUnsigned(data, cursor, ':', "custom object payload length");
            const std::size_t payloadDelimiter = data.find(':', cursor);
            cursor = payloadDelimiter + 1;
            if (cursor >= data.size() || data[cursor] != '{') {
                throw std::runtime_error("invalid serialized custom object opening brace");
            }
            ++cursor;
            if (payloadLength > data.size() - cursor) {
                throw std::runtime_error("serialized custom object exceeds data length");
            }
            cursor += payloadLength;
            if (cursor >= data.size() || data[cursor] != '}') {
                throw std::runtime_error("invalid serialized custom object terminator");
            }
            return cursor + 1;
        }

        const std::size_t propertyCount = readUnsigned(data, cursor, ':', "object property count");
        const std::size_t countDelimiter = data.find(':', cursor);
        cursor = countDelimiter + 1;
        if (cursor >= data.size() || data[cursor] != '{') {
            throw std::runtime_error("invalid serialized object opening brace");
        }
        ++cursor;
        if (propertyCount > data.size() / 4) {
            throw std::runtime_error("serialized object property count exceeds data length");
        }
        for (std::size_t index = 0; index < propertyCount * 2; ++index) {
            cursor = scanSerializedValue(data, cursor, depth + 1);
        }
        if (cursor >= data.size() || data[cursor] != '}') {
            throw std::runtime_error("missing serialized object closing brace");
        }
        return cursor + 1;
    }

    throw std::runtime_error("unsupported PHP serialized value type");
}

SerializedScalar parseScalar(const std::string &data, std::size_t offset, std::size_t end)
{
    SerializedScalar result;
    if (offset >= end || end > data.size()) {
        throw std::runtime_error("invalid serialized scalar range");
    }
    result.type = data[offset];
    if (result.type == 'N') {
        return result;
    }
    if (result.type == 's') {
        const std::size_t length = readUnsigned(data, offset + 2, ':', "string length");
        const std::size_t delimiter = data.find(':', offset + 2);
        const std::size_t quote = delimiter + 1;
        result.value = data.substr(quote + 1, length);
        return result;
    }
    if (result.type == 'b' || result.type == 'i' || result.type == 'd') {
        result.value = data.substr(offset + 2, end - offset - 3);
        return result;
    }
    return result;
}

std::optional<std::string> stringKey(const std::string &data, std::size_t offset, std::size_t end)
{
    if (offset >= end) {
        return std::nullopt;
    }
    if (data[offset] == 's') {
        return parseScalar(data, offset, end).value;
    }
    if (data[offset] == 'i') {
        return parseScalar(data, offset, end).value;
    }
    return std::nullopt;
}

} // namespace

PhpSessionNamespaces parsePhpSessionNamespaces(const std::string &sessionData)
{
    PhpSessionNamespaces namespaces;
    std::size_t offset = 0;
    while (offset < sessionData.size()) {
        bool onlyWhitespace = true;
        for (std::size_t index = offset; index < sessionData.size(); ++index) {
            if (!isWhitespace(static_cast<unsigned char>(sessionData[index]))) {
                onlyWhitespace = false;
                break;
            }
        }
        if (onlyWhitespace) {
            break;
        }

        const std::size_t separator = sessionData.find('|', offset);
        if (separator == std::string::npos) {
            throw std::runtime_error("invalid PHP session data");
        }
        const std::string namespaceName = sessionData.substr(offset, separator - offset);
        const std::size_t valueStart = separator + 1;
        const std::size_t valueEnd = scanSerializedValue(sessionData, valueStart, 0);
        namespaces[namespaceName] = sessionData.substr(valueStart, valueEnd - valueStart);
        offset = valueEnd;
    }
    return namespaces;
}

std::map<std::string, SerializedScalar> parseCustomerSessionNamespace(const std::string &serializedValue)
{
    if (serializedValue.size() < 5 || serializedValue.compare(0, 2, "a:") != 0) {
        throw std::runtime_error("customer session namespace must be a serialized array");
    }
    const std::size_t count = readUnsigned(serializedValue, 2, ':', "array count");
    const std::size_t countDelimiter = serializedValue.find(':', 2);
    std::size_t cursor = countDelimiter + 1;
    if (cursor >= serializedValue.size() || serializedValue[cursor] != '{') {
        throw std::runtime_error("invalid customer session array opening brace");
    }
    ++cursor;

    std::map<std::string, SerializedScalar> result;
    if (count > serializedValue.size() / 4) {
        throw std::runtime_error("customer session property count exceeds data length");
    }
    for (std::size_t index = 0; index < count; ++index) {
        const std::size_t keyStart = cursor;
        const std::size_t keyEnd = scanSerializedValue(serializedValue, cursor, 1);
        const std::optional<std::string> key = stringKey(serializedValue, keyStart, keyEnd);
        cursor = keyEnd;

        const std::size_t valueStart = cursor;
        const std::size_t valueEnd = scanSerializedValue(serializedValue, valueStart, 1);
        if (key.has_value()
            && (*key == "customer_id"
                || *key == "customer_group_id"
                || *key == "customer_email"
                || *key == "is_customer_emulated")) {
            result[*key] = parseScalar(serializedValue, valueStart, valueEnd);
        }
        cursor = valueEnd;
    }
    if (cursor >= serializedValue.size() || serializedValue[cursor] != '}') {
        throw std::runtime_error("invalid customer session array closing brace");
    }
    return result;
}

std::string decodePhpSessionData(const std::string &data)
{
    if (data.size() < 4 || data[0] != ':') {
        return data;
    }
    const std::string prefix = data.substr(0, 4);
    if (prefix == ":sn:" || prefix == ":lz:" || prefix == ":l4:") {
        throw std::runtime_error("unsupported PHP session compression format");
    }
    if (prefix != ":gz:") {
        return data;
    }

    z_stream stream{};
    if (inflateInit(&stream) != Z_OK) {
        throw std::runtime_error("could not initialize PHP session decompression");
    }
    struct InflateGuard {
        z_stream *stream;
        ~InflateGuard() { inflateEnd(stream); }
    } guard{&stream};

    const std::string compressed = data.substr(4);
    if (compressed.size() > std::numeric_limits<uInt>::max()) {
        throw std::runtime_error("compressed PHP session data is too large");
    }
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(compressed.data()));
    stream.avail_in = static_cast<uInt>(compressed.size());

    std::string decoded;
    std::array<char, 32768> chunk{};
    while (true) {
        stream.next_out = reinterpret_cast<Bytef *>(chunk.data());
        stream.avail_out = static_cast<uInt>(chunk.size());
        const int status = inflate(&stream, Z_NO_FLUSH);
        const std::size_t produced = chunk.size() - stream.avail_out;
        if (decoded.size() + produced > MaxDecodedSessionDataSize) {
            throw std::runtime_error("decompressed PHP session data exceeds the supported size");
        }
        decoded.append(chunk.data(), produced);
        if (status == Z_STREAM_END) {
            return decoded;
        }
        if (status != Z_OK || (produced == 0 && stream.avail_in == 0)) {
            throw std::runtime_error("could not decompress PHP session data");
        }
    }
}

std::optional<std::string> phpSessionIdFromCookieHeader(const std::string &cookieHeader)
{
    const std::vector<std::string> names = {"PHPSESSID", "frontend"};
    std::map<std::string, std::string> cookies;
    std::size_t offset = 0;
    while (offset < cookieHeader.size()) {
        const std::size_t separator = cookieHeader.find(';', offset);
        const std::size_t end = separator == std::string::npos ? cookieHeader.size() : separator;
        const std::string part = cookieHeader.substr(offset, end - offset);
        const std::size_t equal = part.find('=');
        if (equal != std::string::npos) {
            std::size_t keyStart = 0;
            std::size_t keyEnd = equal;
            while (keyStart < keyEnd && std::isspace(static_cast<unsigned char>(part[keyStart]))) {
                ++keyStart;
            }
            while (keyEnd > keyStart && std::isspace(static_cast<unsigned char>(part[keyEnd - 1]))) {
                --keyEnd;
            }
            std::size_t valueStart = equal + 1;
            while (valueStart < part.size() && std::isspace(static_cast<unsigned char>(part[valueStart]))) {
                ++valueStart;
            }
            std::string value = part.substr(valueStart);
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) {
                value.pop_back();
            }
            if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
                value = value.substr(1, value.size() - 2);
            }
            cookies.emplace(part.substr(keyStart, keyEnd - keyStart), std::move(value));
        }
        if (separator == std::string::npos) {
            break;
        }
        offset = separator + 1;
    }

    for (const std::string &name : names) {
        const auto cookie = cookies.find(name);
        if (cookie != cookies.end()) {
            return cookie->second;
        }
    }
    return std::nullopt;
}

bool isSafePhpSessionId(const std::string &sessionId)
{
    if (sessionId.size() < 16 || sessionId.size() > 128) {
        return false;
    }
    for (unsigned char value : sessionId) {
        const bool alpha = (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z');
        const bool digit = value >= '0' && value <= '9';
        if (!alpha && !digit && value != ',' && value != '-') {
            return false;
        }
    }
    return true;
}

} // namespace detail
} // namespace m2energetic
