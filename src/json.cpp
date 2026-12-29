#include "json.hpp"

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace m2energetic {
namespace detail {
namespace {

class JsonParser {
public:
    JsonParser(const std::string &source, std::string path)
        : source(source)
        , path(std::move(path))
    {
    }

    YamlNode parse()
    {
        skipWhitespace();
        YamlNode result = parseValue(0);
        skipWhitespace();
        if (position != source.size()) {
            fail("unexpected trailing JSON content");
        }
        return result;
    }

private:
    const std::string &source;
    std::string path;
    std::size_t position = 0;

    [[noreturn]] void fail(const std::string &message) const
    {
        throw std::runtime_error(path + ": invalid JSON at byte " + std::to_string(position) + ": " + message);
    }

    void skipWhitespace()
    {
        while (position < source.size()
            && (source[position] == ' ' || source[position] == '\t'
                || source[position] == '\n' || source[position] == '\r')) {
            ++position;
        }
    }

    bool consume(char expected)
    {
        skipWhitespace();
        if (position < source.size() && source[position] == expected) {
            ++position;
            return true;
        }
        return false;
    }

    YamlNode parseValue(std::size_t depth)
    {
        if (depth > 256) {
            fail("nesting depth exceeds the supported limit");
        }
        skipWhitespace();
        if (position >= source.size()) {
            fail("unexpected end of JSON input");
        }
        switch (source[position]) {
            case 'n': return parseLiteral("null", YamlNode{});
            case 't': return parseLiteral("true", scalar("true", YamlNode::ScalarKind::Bool));
            case 'f': return parseLiteral("false", scalar("false", YamlNode::ScalarKind::Bool));
            case '"': return scalar(parseString(), YamlNode::ScalarKind::String);
            case '[': return parseArray(depth);
            case '{': return parseObject(depth);
            default: return parseNumber();
        }
    }

    YamlNode parseLiteral(const char *literal, YamlNode value)
    {
        const std::string expected(literal);
        if (source.compare(position, expected.size(), expected) != 0) {
            fail("invalid literal");
        }
        position += expected.size();
        return value;
    }

    static YamlNode scalar(const std::string &value, YamlNode::ScalarKind kind)
    {
        YamlNode result;
        result.type = YamlNode::Type::Scalar;
        result.scalarKind = kind;
        result.value = value;
        return result;
    }

    std::string parseString()
    {
        if (source[position] != '"') {
            fail("expected a string");
        }
        ++position;
        std::string result;
        while (position < source.size()) {
            const unsigned char current = static_cast<unsigned char>(source[position++]);
            if (current == '"') {
                return result;
            }
            if (current < 0x20) {
                fail("unescaped control character in string");
            }
            if (current != '\\') {
                result.push_back(static_cast<char>(current));
                continue;
            }
            if (position >= source.size()) {
                fail("unterminated string escape");
            }
            const char escaped = source[position++];
            switch (escaped) {
                case '"': result.push_back('"'); break;
                case '\\': result.push_back('\\'); break;
                case '/': result.push_back('/'); break;
                case 'b': result.push_back('\b'); break;
                case 'f': result.push_back('\f'); break;
                case 'n': result.push_back('\n'); break;
                case 'r': result.push_back('\r'); break;
                case 't': result.push_back('\t'); break;
                case 'u': result += parseUnicodeEscape(); break;
                default: fail("unsupported string escape"); break;
            }
        }
        fail("unterminated string");
    }

    static void appendUtf8(std::string &result, unsigned int codePoint)
    {
        if (codePoint <= 0x7f) {
            result.push_back(static_cast<char>(codePoint));
        } else if (codePoint <= 0x7ff) {
            result.push_back(static_cast<char>(0xc0 | (codePoint >> 6)));
            result.push_back(static_cast<char>(0x80 | (codePoint & 0x3f)));
        } else if (codePoint <= 0xffff) {
            result.push_back(static_cast<char>(0xe0 | (codePoint >> 12)));
            result.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | (codePoint & 0x3f)));
        } else {
            result.push_back(static_cast<char>(0xf0 | (codePoint >> 18)));
            result.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | (codePoint & 0x3f)));
        }
    }

    unsigned int parseHex4()
    {
        if (position + 4 > source.size()) {
            fail("incomplete unicode escape");
        }
        unsigned int result = 0;
        for (std::size_t index = 0; index < 4; ++index) {
            const char current = source[position++];
            result <<= 4;
            if (current >= '0' && current <= '9') result += static_cast<unsigned int>(current - '0');
            else if (current >= 'a' && current <= 'f') result += static_cast<unsigned int>(current - 'a' + 10);
            else if (current >= 'A' && current <= 'F') result += static_cast<unsigned int>(current - 'A' + 10);
            else fail("invalid unicode escape");
        }
        return result;
    }

    std::string parseUnicodeEscape()
    {
        unsigned int codePoint = parseHex4();
        if (codePoint >= 0xd800 && codePoint <= 0xdbff) {
            if (position + 2 > source.size() || source[position] != '\\' || source[position + 1] != 'u') {
                fail("high surrogate without a low surrogate");
            }
            position += 2;
            const unsigned int low = parseHex4();
            if (low < 0xdc00 || low > 0xdfff) {
                fail("invalid low surrogate");
            }
            codePoint = 0x10000 + ((codePoint - 0xd800) << 10) + (low - 0xdc00);
        } else if (codePoint >= 0xdc00 && codePoint <= 0xdfff) {
            fail("unexpected low surrogate");
        }
        std::string result;
        appendUtf8(result, codePoint);
        return result;
    }

    YamlNode parseNumber()
    {
        const std::size_t start = position;
        if (position < source.size() && source[position] == '-') {
            ++position;
        }
        if (position >= source.size()) {
            fail("invalid number");
        }
        if (source[position] == '0') {
            ++position;
        } else if (source[position] >= '1' && source[position] <= '9') {
            while (position < source.size() && std::isdigit(static_cast<unsigned char>(source[position]))) {
                ++position;
            }
        } else {
            fail("invalid number");
        }
        bool floating = false;
        if (position < source.size() && source[position] == '.') {
            floating = true;
            ++position;
            const std::size_t digits = position;
            while (position < source.size() && std::isdigit(static_cast<unsigned char>(source[position]))) {
                ++position;
            }
            if (position == digits) {
                fail("invalid number fraction");
            }
        }
        if (position < source.size() && (source[position] == 'e' || source[position] == 'E')) {
            floating = true;
            ++position;
            if (position < source.size() && (source[position] == '+' || source[position] == '-')) {
                ++position;
            }
            const std::size_t digits = position;
            while (position < source.size() && std::isdigit(static_cast<unsigned char>(source[position]))) {
                ++position;
            }
            if (position == digits) {
                fail("invalid number exponent");
            }
        }
        return scalar(
            source.substr(start, position - start),
            floating ? YamlNode::ScalarKind::Float : YamlNode::ScalarKind::Integer);
    }

    YamlNode parseArray(std::size_t depth)
    {
        ++position;
        YamlNode result;
        result.type = YamlNode::Type::Sequence;
        if (consume(']')) {
            return result;
        }
        while (true) {
            result.sequence.push_back(parseValue(depth + 1));
            if (consume(']')) {
                return result;
            }
            if (!consume(',')) {
                fail("expected ',' or ']' in array");
            }
        }
    }

    YamlNode parseObject(std::size_t depth)
    {
        ++position;
        YamlNode result;
        result.type = YamlNode::Type::Mapping;
        if (consume('}')) {
            return result;
        }
        while (true) {
            skipWhitespace();
            if (position >= source.size() || source[position] != '"') {
                fail("expected an object key");
            }
            const std::string key = parseString();
            if (!consume(':')) {
                fail("expected ':' after object key");
            }
            if (result.hasKey(key)) {
                fail("duplicate object key " + key);
            }
            result.mapping.emplace_back(key, parseValue(depth + 1));
            if (consume('}')) {
                return result;
            }
            if (!consume(',')) {
                fail("expected ',' or '}' in object");
            }
        }
    }
};

void encodeString(std::string &result, const std::string &value)
{
    static const char hex[] = "0123456789abcdef";
    result.push_back('"');
    for (unsigned char character : value) {
        switch (character) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\b': result += "\\b"; break;
            case '\f': result += "\\f"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default:
                if (character < 0x20) {
                    result += "\\u00";
                    result.push_back(hex[(character >> 4) & 0xf]);
                    result.push_back(hex[character & 0xf]);
                } else {
                    result.push_back(static_cast<char>(character));
                }
                break;
        }
    }
    result.push_back('"');
}

void encodeValue(std::string &result, const YamlNode &value)
{
    switch (value.type) {
        case YamlNode::Type::Null:
            result += "null";
            break;
        case YamlNode::Type::Sequence:
            result.push_back('[');
            for (std::size_t index = 0; index < value.sequence.size(); ++index) {
                if (index != 0) result.push_back(',');
                encodeValue(result, value.sequence[index]);
            }
            result.push_back(']');
            break;
        case YamlNode::Type::Mapping:
            result.push_back('{');
            for (std::size_t index = 0; index < value.mapping.size(); ++index) {
                if (index != 0) result.push_back(',');
                encodeString(result, value.mapping[index].first);
                result.push_back(':');
                encodeValue(result, value.mapping[index].second);
            }
            result.push_back('}');
            break;
        case YamlNode::Type::Scalar:
            switch (value.scalarKind) {
                case YamlNode::ScalarKind::Null:
                    result += "null";
                    break;
                case YamlNode::ScalarKind::Bool:
                case YamlNode::ScalarKind::Integer:
                    result += value.value;
                    break;
                case YamlNode::ScalarKind::Float:
                    result += value.value;
                    break;
                case YamlNode::ScalarKind::String:
                    encodeString(result, value.value);
                    break;
            }
            break;
    }
}

} // namespace

YamlNode parseJson(const std::string &source, const std::string &path)
{
    JsonParser parser(source, path);
    return parser.parse();
}

std::string encodeJson(const YamlNode &value)
{
    std::string result;
    encodeValue(result, value);
    return result;
}

} // namespace detail
} // namespace m2energetic
