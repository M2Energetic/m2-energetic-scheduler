#include "yaml.hpp"

#include "text.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <fstream>
#include <limits>
#include <stdexcept>

namespace m2energetic {
namespace detail {
namespace {

struct Line {
    std::size_t number = 0;
    std::size_t indent = 0;
    std::string text;
    bool blank = false;
};

bool isBlank(const std::string &value)
{
    for (unsigned char character : value) {
        if (!std::isspace(character)) {
            return false;
        }
    }
    return true;
}

std::string trimComment(const std::string &value)
{
    bool single = false;
    bool doubleQuote = false;
    bool escaped = false;
    for (std::size_t index = 0; index < value.size(); ++index) {
        const char current = value[index];
        if (doubleQuote) {
            if (escaped) {
                escaped = false;
            } else if (current == '\\') {
                escaped = true;
            } else if (current == '"') {
                doubleQuote = false;
            }
            continue;
        }
        if (single) {
            if (current == '\'') {
                single = false;
            }
            continue;
        }
        if (current == '"') {
            doubleQuote = true;
        } else if (current == '\'') {
            single = true;
        } else if (current == '#' && (index == 0 || std::isspace(static_cast<unsigned char>(value[index - 1])))) {
            return value.substr(0, index);
        }
    }
    return value;
}

std::string unquote(const std::string &value)
{
    if (value.size() < 2) {
        return value;
    }
    const char quote = value.front();
    if ((quote != '\'' && quote != '"') || value.back() != quote) {
        return value;
    }
    std::string result;
    result.reserve(value.size() - 2);
    if (quote == '\'') {
        for (std::size_t index = 1; index + 1 < value.size(); ++index) {
            if (value[index] == '\'' && index + 2 < value.size() && value[index + 1] == '\'') {
                result.push_back('\'');
                ++index;
            } else {
                result.push_back(value[index]);
            }
        }
        return result;
    }

    for (std::size_t index = 1; index + 1 < value.size(); ++index) {
        const char current = value[index];
        if (current != '\\') {
            result.push_back(current);
            continue;
        }
        if (++index + 1 > value.size()) {
            throw std::runtime_error("invalid YAML escape in quoted scalar");
        }
        const char escaped = value[index];
        switch (escaped) {
            case '0': result.push_back('\0'); break;
            case 'a': result.push_back('\a'); break;
            case 'b': result.push_back('\b'); break;
            case 't': result.push_back('\t'); break;
            case 'n': result.push_back('\n'); break;
            case 'v': result.push_back('\v'); break;
            case 'f': result.push_back('\f'); break;
            case 'r': result.push_back('\r'); break;
            case 'e': result.push_back('\x1b'); break;
            case ' ': result.push_back(' '); break;
            case '"': result.push_back('"'); break;
            case '/': result.push_back('/'); break;
            case '\\': result.push_back('\\'); break;
            case '\n': break;
            default: result.push_back(escaped); break;
        }
    }
    return result;
}

std::size_t indentation(const std::string &line)
{
    std::size_t result = 0;
    while (result < line.size() && line[result] == ' ') {
        ++result;
    }
    if (result < line.size() && line[result] == '\t') {
        throw std::runtime_error("tabs are not supported for YAML indentation");
    }
    return result;
}

class Parser {
public:
    Parser(const std::string &source, std::string path)
        : source(source)
        , path(std::move(path))
    {
    }

    YamlNode parse()
    {
        splitLines();
        if (lines.empty()) {
            return YamlNode{};
        }
        const std::size_t indent = lines.front().indent;
        YamlNode result = parseBlock(0, indent);
        if (index < lines.size()) {
            fail(lines[index], "unexpected YAML content");
        }
        return result;
    }

private:
    std::string source;
    std::string path;
    std::vector<Line> lines;
    std::size_t index = 0;

    [[noreturn]] void fail(const Line &line, const std::string &message) const
    {
        throw std::runtime_error(path + ":" + std::to_string(line.number) + ": " + message);
    }

    void splitLines()
    {
        std::vector<std::pair<std::size_t, std::string>> physicalLines;
        std::size_t physicalLineNumber = 0;
        std::size_t start = 0;
        while (start < source.size()) {
            ++physicalLineNumber;
            const std::size_t end = source.find('\n', start);
            std::string raw = end == std::string::npos
                ? source.substr(start)
                : source.substr(start, end - start);
            if (!raw.empty() && raw.back() == '\r') {
                raw.pop_back();
            }
            physicalLines.emplace_back(physicalLineNumber, std::move(raw));
            if (end == std::string::npos) {
                break;
            }
            start = end + 1;
        }

        std::vector<std::pair<std::size_t, std::string>> logicalLines;
        bool inDoubleQuote = false;
        bool inSingleQuote = false;
        bool escaped = false;
        std::string logical;
        std::size_t logicalLineNumber = 0;

        auto scanQuoteState = [&](const std::string &text, bool beginEscaped) {
            bool localEscaped = beginEscaped;
            for (char current : text) {
                if (inDoubleQuote) {
                    if (localEscaped) {
                        localEscaped = false;
                    } else if (current == '\\') {
                        localEscaped = true;
                    } else if (current == '"') {
                        inDoubleQuote = false;
                    }
                    continue;
                }
                if (inSingleQuote) {
                    if (current == '\'') {
                        inSingleQuote = false;
                    }
                    continue;
                }
                if (current == '"') {
                    inDoubleQuote = true;
                } else if (current == '\'') {
                    inSingleQuote = true;
                }
            }
            escaped = localEscaped;
        };

        auto trailingBackslashIsLineContinuation = [](const std::string &text) {
            std::size_t count = 0;
            for (std::size_t index = text.size(); index > 0 && text[index - 1] == '\\'; --index) {
                ++count;
            }
            return (count % 2) == 1;
        };

        auto appendContinuation = [&](const std::string &nextRaw) {
            if (inDoubleQuote) {
                // YAML folded double-quoted scalars: strip the indentation of the
                // continuation line and join without inserting a space. A trailing
                // backslash escapes the line break and is removed.
                const std::size_t first = nextRaw.find_first_not_of(" \t");
                const std::string next = first == std::string::npos ? std::string() : nextRaw.substr(first);
                if (trailingBackslashIsLineContinuation(logical)) {
                    logical.pop_back();
                }
                logical += next;
            } else {
                const std::size_t first = nextRaw.find_first_not_of(" \t");
                const std::string next = first == std::string::npos ? std::string() : nextRaw.substr(first);
                logical.push_back(' ');
                logical += next;
            }
        };

        for (const auto &physical : physicalLines) {
            const std::size_t number = physical.first;
            const std::string &raw = physical.second;
            if (logical.empty()) {
                logicalLineNumber = number;
                logical = raw;
                scanQuoteState(raw, false);
            } else if (inDoubleQuote || inSingleQuote) {
                appendContinuation(raw);
                // The appended text starts in the quote state from the previous line.
                const std::size_t first = raw.find_first_not_of(" \t");
                const std::string next = first == std::string::npos ? std::string() : raw.substr(first);
                if (inDoubleQuote && trailingBackslashIsLineContinuation(logical)) {
                    // The escaped line break remains pending until the next line arrives.
                } else {
                    scanQuoteState(next, false);
                }
            } else {
                logicalLines.emplace_back(logicalLineNumber, logical);
                logicalLineNumber = number;
                logical = raw;
                scanQuoteState(raw, false);
            }
            // A double-quoted scalar with a trailing backslash continues on the next physical line.
            if (!inDoubleQuote && !inSingleQuote) {
                logicalLines.emplace_back(logicalLineNumber, logical);
                logical.clear();
            }
        }
        if (!logical.empty()) {
            logicalLines.emplace_back(logicalLineNumber, logical);
        }

        for (const auto &entry : logicalLines) {
            const std::size_t lineNumber = entry.first;
            const std::string &raw = entry.second;
            const std::string withoutComment = trimComment(raw);
            if (isBlank(withoutComment)) {
                lines.push_back(Line{lineNumber, 0, {}, true});
            } else {
                const std::size_t indent = indentation(withoutComment);
                lines.push_back(Line{lineNumber, indent, withoutComment.substr(indent), false});
            }
        }
    }

    std::size_t nextContentLine() const
    {
        std::size_t cursor = index;
        while (cursor < lines.size() && lines[cursor].blank) {
            ++cursor;
        }
        return cursor;
    }

    YamlNode parseBlock(std::size_t cursor, std::size_t expectedIndent)
    {
        index = nextContentLine();
        if (index >= lines.size()) {
            return YamlNode{};
        }
        if (lines[index].indent < expectedIndent) {
            return YamlNode{};
        }
        if (lines[index].indent > expectedIndent) {
            fail(lines[index], "unexpected YAML indentation");
        }
        if (lines[index].text == "-" || lines[index].text.compare(0, 2, "- ") == 0) {
            return parseSequence(expectedIndent);
        }
        if (!lines[index].text.empty()
            && (lines[index].text.front() == '[' || lines[index].text.front() == '{')) {
            const std::string value = lines[index].text;
            ++index;
            return parseFlow(value);
        }
        if (findKeySeparator(lines[index].text) == std::string::npos) {
            const std::string value = lines[index].text;
            const std::size_t ownerIndent = lines[index].indent;
            ++index;
            return parseValue(value, ownerIndent);
        }
        return parseMapping(expectedIndent);
    }

    YamlNode parseSequence(std::size_t expectedIndent)
    {
        YamlNode result;
        result.type = YamlNode::Type::Sequence;
        while (true) {
            index = nextContentLine();
            if (index >= lines.size() || lines[index].indent < expectedIndent) {
                break;
            }
            if (lines[index].indent > expectedIndent) {
                fail(lines[index], "unexpected YAML indentation in sequence");
            }
            const std::string &text = lines[index].text;
            if (text != "-" && text.compare(0, 2, "- ") != 0) {
                break;
            }
            const std::string remainder = text.size() == 1 ? std::string() : text.substr(2);
            const std::string valueText = trimComment(remainder);
            const std::size_t itemIndent = expectedIndent + 2;
            ++index;

            if (valueText.empty()) {
                const std::size_t next = nextContentLine();
                if (next >= lines.size() || lines[next].indent <= expectedIndent) {
                    result.sequence.push_back(YamlNode{});
                } else {
                    result.sequence.push_back(parseBlock(next, lines[next].indent));
                }
                continue;
            }

            const std::size_t separator = findKeySeparator(valueText);
            if (separator != std::string::npos) {
                // A sequence item can be a mapping whose first key is on the dash line.
                const std::string key = unquote(valueText.substr(0, separator));
                const std::string rest = valueText.substr(separator + 1);
                YamlNode mapping;
                mapping.type = YamlNode::Type::Mapping;
                mapping.mapping.emplace_back(key, parseValue(rest, itemIndent));
                // Continue mapping keys at the item indentation. Continuation
                // lines of a plain scalar can be more deeply indented and are
                // consumed by parseValue above.
                const std::size_t savedIndent = itemIndent;
                while (true) {
                    const std::size_t next = nextContentLine();
                    if (next >= lines.size() || lines[next].indent != savedIndent) {
                        break;
                    }
                    if (lines[next].text == "-" || lines[next].text.compare(0, 2, "- ") == 0) {
                        break;
                    }
                    const std::string &nextText = lines[next].text;
                    const std::size_t nextSeparator = findKeySeparator(nextText);
                    if (nextSeparator == std::string::npos) {
                        break;
                    }
                    const std::string nextKey = unquote(nextText.substr(0, nextSeparator));
                    const std::string nextRest = nextText.substr(nextSeparator + 1);
                    ++index;
                    mapping.mapping.emplace_back(nextKey, parseValue(nextRest, savedIndent));
                }
                result.sequence.push_back(std::move(mapping));
                continue;
            }

            result.sequence.push_back(parseValue(valueText, expectedIndent));
        }
        return result;
    }

    YamlNode parseMapping(std::size_t expectedIndent)
    {
        YamlNode result;
        result.type = YamlNode::Type::Mapping;
        while (true) {
            index = nextContentLine();
            if (index >= lines.size() || lines[index].indent < expectedIndent) {
                break;
            }
            if (lines[index].indent > expectedIndent) {
                fail(lines[index], "unexpected YAML indentation in mapping");
            }
            if (lines[index].text == "-" || lines[index].text.compare(0, 2, "- ") == 0) {
                break;
            }
            const std::string &text = lines[index].text;
            const std::size_t separator = findKeySeparator(text);
            if (separator == std::string::npos) {
                fail(lines[index], "expected a mapping key");
            }
            const std::string rawKey = text.substr(0, separator);
            const std::string key = unquote(rawKey);
            const std::string remainder = text.substr(separator + 1);
            const std::size_t lineNumber = lines[index].number;
            ++index;
            YamlNode value = parseValue(remainder, expectedIndent);
            const bool quotedKey = !rawKey.empty()
                && (rawKey.front() == '"' || rawKey.front() == '\'');
            if (!value.find(key) && value.type == YamlNode::Type::Null
                && key.empty() && !quotedKey) {
                fail(Line{lineNumber, expectedIndent, text, false}, "empty mapping key");
            }
            if (result.hasKey(key)) {
                fail(Line{lineNumber, expectedIndent, text, false}, "duplicate mapping key " + key);
            }
            result.mapping.emplace_back(key, std::move(value));
        }
        return result;
    }

    static std::size_t findKeySeparator(const std::string &text)
    {
        bool single = false;
        bool doubleQuote = false;
        bool escaped = false;
        for (std::size_t index = 0; index < text.size(); ++index) {
            const char current = text[index];
            if (doubleQuote) {
                if (escaped) {
                    escaped = false;
                } else if (current == '\\') {
                    escaped = true;
                } else if (current == '"') {
                    doubleQuote = false;
                }
                continue;
            }
            if (single) {
                if (current == '\'') {
                    single = false;
                }
                continue;
            }
            if (current == '"') {
                doubleQuote = true;
            } else if (current == '\'') {
                single = true;
            } else if (current == ':' && (index + 1 == text.size() || std::isspace(static_cast<unsigned char>(text[index + 1])))) {
                return index;
            }
        }
        return std::string::npos;
    }

    YamlNode parseValue(const std::string &raw, std::size_t ownerIndent)
    {
        std::string value = trimComment(raw);
        const std::size_t leading = value.find_first_not_of(' ');
        if (leading == std::string::npos) {
            const std::size_t next = nextContentLine();
            if (next >= lines.size()) {
                return YamlNode{};
            }
            const Line &nextLine = lines[next];
            const bool sequenceAtOwnerIndent = nextLine.indent == ownerIndent
                && (nextLine.text == "-" || nextLine.text.compare(0, 2, "- ") == 0);
            if (nextLine.indent < ownerIndent
                || (nextLine.indent == ownerIndent && !sequenceAtOwnerIndent)) {
                return YamlNode{};
            }
            return parseBlock(next, nextLine.indent);
        }
        value = value.substr(leading);
        if (value.empty()) {
            return YamlNode{};
        }
        if (value.compare(0, 1, "!") == 0) {
            const std::size_t space = value.find(' ');
            if (space == std::string::npos) {
                return YamlNode{};
            }
            value = value.substr(space + 1);
        }
        if (value == "|" || value == "|-" || value == "|+" || value == ">"
            || value == ">-" || value == ">+") {
            return parseBlockScalar(value, ownerIndent);
        }
        if (value.front() == '[' || value.front() == '{') {
            return parseFlow(value);
        }
        if (value.front() == '\'' || value.front() == '"') {
            return scalar(unquote(value));
        }
        if (value == "null" || value == "Null" || value == "NULL" || value == "~") {
            return YamlNode{};
        }
        if (value == "true" || value == "True" || value == "TRUE") {
            return scalar("true", YamlNode::ScalarKind::Bool);
        }
        if (value == "false" || value == "False" || value == "FALSE") {
            return scalar("false", YamlNode::ScalarKind::Bool);
        }
        std::string folded = value;
        while (true) {
            const std::size_t next = nextContentLine();
            if (next >= lines.size() || lines[next].indent <= ownerIndent) {
                break;
            }
            folded.push_back(' ');
            folded += lines[next].text;
            index = next + 1;
        }
        return scalar(folded, inferScalarKind(folded));
    }

    static YamlNode::ScalarKind inferScalarKind(const std::string &value)
    {
        if (value.empty()) {
            return YamlNode::ScalarKind::String;
        }
        std::size_t position = 0;
        if (value[position] == '-' || value[position] == '+') {
            ++position;
        }
        bool digits = false;
        bool dot = false;
        for (; position < value.size(); ++position) {
            const char current = value[position];
            if (current >= '0' && current <= '9') {
                digits = true;
            } else if (current == '.' && !dot) {
                dot = true;
            } else {
                return YamlNode::ScalarKind::String;
            }
        }
        if (!digits) {
            return YamlNode::ScalarKind::String;
        }
        return dot ? YamlNode::ScalarKind::Float : YamlNode::ScalarKind::Integer;
    }

    YamlNode scalar(
        const std::string &value,
        YamlNode::ScalarKind kind = YamlNode::ScalarKind::String) const
    {
        YamlNode result;
        result.type = YamlNode::Type::Scalar;
        result.scalarKind = kind;
        result.value = value;
        return result;
    }

    YamlNode parseBlockScalar(const std::string &marker, std::size_t ownerIndent)
    {
        const bool folded = marker[0] == '>';
        const bool chompStrip = marker.find('-') != std::string::npos;
        const bool chompKeep = marker.find('+') != std::string::npos;
        std::vector<std::string> content;
        std::size_t blockIndent = std::numeric_limits<std::size_t>::max();

        std::size_t cursor = index;
        while (cursor < lines.size()) {
            const Line &line = lines[cursor];
            if (line.blank) {
                content.emplace_back();
                ++cursor;
                continue;
            }
            if (line.indent <= ownerIndent) {
                break;
            }
            if (blockIndent == std::numeric_limits<std::size_t>::max()) {
                blockIndent = line.indent;
            }
            if (line.indent < blockIndent) {
                break;
            }
            content.emplace_back(std::string(line.indent - blockIndent, ' ') + line.text);
            ++cursor;
        }
        index = cursor;

        std::string result;
        for (std::size_t position = 0; position < content.size(); ++position) {
            if (position != 0) {
                if (folded && !content[position].empty() && !content[position - 1].empty()) {
                    result.push_back(' ');
                } else {
                    result.push_back('\n');
                }
            }
            result += content[position];
        }
        if (!chompStrip && !content.empty()) {
            result.push_back('\n');
        } else if (chompKeep) {
            result.push_back('\n');
        }
        return scalar(result);
    }

    YamlNode parseFlow(const std::string &value)
    {
        std::size_t position = 0;
        return parseFlowValue(value, position);
    }

    YamlNode parseFlowValue(const std::string &value, std::size_t &position)
    {
        while (position < value.size() && std::isspace(static_cast<unsigned char>(value[position]))) {
            ++position;
        }
        if (position >= value.size()) {
            throw std::runtime_error(path + ": unexpected end of flow YAML");
        }
        if (value[position] == '[') {
            ++position;
            YamlNode result;
            result.type = YamlNode::Type::Sequence;
            while (true) {
                while (position < value.size() && std::isspace(static_cast<unsigned char>(value[position]))) {
                    ++position;
                }
                if (position < value.size() && value[position] == ']') {
                    ++position;
                    return result;
                }
                result.sequence.push_back(parseFlowValue(value, position));
                while (position < value.size() && std::isspace(static_cast<unsigned char>(value[position]))) {
                    ++position;
                }
                if (position < value.size() && value[position] == ',') {
                    ++position;
                    continue;
                }
                if (position < value.size() && value[position] == ']') {
                    ++position;
                    return result;
                }
                throw std::runtime_error(path + ": invalid flow sequence");
            }
        }
        if (value[position] == '{') {
            ++position;
            YamlNode result;
            result.type = YamlNode::Type::Mapping;
            while (true) {
                while (position < value.size() && std::isspace(static_cast<unsigned char>(value[position]))) {
                    ++position;
                }
                if (position < value.size() && value[position] == '}') {
                    ++position;
                    return result;
                }
                const std::size_t keyStart = position;
                if (value[position] == '\'' || value[position] == '"') {
                    const char quote = value[position++];
                    while (position < value.size() && value[position] != quote) {
                        ++position;
                    }
                    if (position >= value.size()) {
                        throw std::runtime_error(path + ": unterminated flow mapping key");
                    }
                    ++position;
                } else {
                    while (position < value.size() && value[position] != ':' && value[position] != ','
                        && value[position] != '}') {
                        ++position;
                    }
                }
                const std::string key = unquote(value.substr(keyStart, position - keyStart));
                while (position < value.size() && std::isspace(static_cast<unsigned char>(value[position]))) {
                    ++position;
                }
                if (position >= value.size() || value[position] != ':') {
                    throw std::runtime_error(path + ": invalid flow mapping");
                }
                ++position;
                YamlNode entry = parseFlowValue(value, position);
                result.mapping.emplace_back(key, std::move(entry));
                while (position < value.size() && std::isspace(static_cast<unsigned char>(value[position]))) {
                    ++position;
                }
                if (position < value.size() && value[position] == ',') {
                    ++position;
                    continue;
                }
                if (position < value.size() && value[position] == '}') {
                    ++position;
                    return result;
                }
                throw std::runtime_error(path + ": invalid flow mapping");
            }
        }
        if (value[position] == '\'' || value[position] == '"') {
            const char quote = value[position++];
            const std::size_t start = position;
            bool escaped = false;
            while (position < value.size()) {
                const char current = value[position++];
                if (quote == '"' && current == '\\' && !escaped) {
                    escaped = true;
                    continue;
                }
                if (current == quote && !escaped) {
                    return scalar(unquote(value.substr(start - 1, position - (start - 1))));
                }
                escaped = false;
            }
            throw std::runtime_error(path + ": unterminated flow scalar");
        }
        const std::size_t start = position;
        while (position < value.size() && value[position] != ',' && value[position] != ']' && value[position] != '}') {
            ++position;
        }
        const std::string text = trim(value.substr(start, position - start));
        if (text == "null" || text == "Null" || text == "NULL" || text == "~" || text.empty()) {
            return YamlNode{};
        }
        if (text == "true" || text == "True" || text == "TRUE") {
            return scalar("true", YamlNode::ScalarKind::Bool);
        }
        if (text == "false" || text == "False" || text == "FALSE") {
            return scalar("false", YamlNode::ScalarKind::Bool);
        }
        return scalar(text, inferScalarKind(text));
    }
};

} // namespace

const YamlNode *YamlNode::find(const std::string &key) const
{
    for (const auto &entry : mapping) {
        if (entry.first == key) {
            return &entry.second;
        }
    }
    return nullptr;
}

YamlNode *YamlNode::find(const std::string &key)
{
    for (auto &entry : mapping) {
        if (entry.first == key) {
            return &entry.second;
        }
    }
    return nullptr;
}

bool YamlNode::hasKey(const std::string &key) const
{
    return find(key) != nullptr;
}

YamlNode parseYamlFile(const std::string &path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("failed to read YAML file " + path);
    }
    const std::istreambuf_iterator<char> begin(input);
    const std::istreambuf_iterator<char> end;
    return parseYaml(std::string(begin, end), path);
}

YamlNode parseYaml(const std::string &source, const std::string &path)
{
    Parser parser(source, path);
    return parser.parse();
}

} // namespace detail
} // namespace m2energetic

namespace m2energetic {
namespace detail {

namespace {

bool yamlScalarNeedsQuotes(const std::string &value)
{
    if (value.empty()) {
        return true;
    }
    if (value == "null" || value == "Null" || value == "NULL"
        || value == "true" || value == "false" || value == "True" || value == "False"
        || value == "yes" || value == "no" || value == "on" || value == "off") {
        return true;
    }
    if (value.front() == ' ' || value.back() == ' '
        || value.front() == '\t' || value.back() == '\t') {
        return true;
    }
    const char first = value.front();
    if (first == '-' || first == '?' || first == ':' || first == ',' || first == '['
        || first == ']' || first == '{' || first == '}' || first == '#' || first == '&'
        || first == '*' || first == '!' || first == '|' || first == '>' || first == '\''
        || first == '"' || first == '%' || first == '@' || first == '`') {
        return true;
    }
    for (char character : value) {
        if (character == '\n' || character == '\r' || character == '\t'
            || character == ':' || character == '#' || character == '[' || character == ']'
            || character == '{' || character == '}' || character == ',' || character == '&'
            || character == '*' || character == '!' || character == '|' || character == '>'
            || character == '\'' || character == '"' || character == '%' || character == '@'
            || character == '`') {
            return true;
        }
    }
    return false;
}

std::string quoteYamlScalar(const std::string &value)
{
    std::string result = "\"";
    for (unsigned char character : value) {
        switch (character) {
            case '\\': result += "\\\\"; break;
            case '"': result += "\\\""; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            case '\0': result += "\\0"; break;
            default: result.push_back(static_cast<char>(character)); break;
        }
    }
    result.push_back('"');
    return result;
}

std::string scalarYaml(const YamlNode &node)
{
    if (node.type == YamlNode::Type::Null) {
        return "null";
    }
    if (node.type != YamlNode::Type::Scalar) {
        return "";
    }
    switch (node.scalarKind) {
        case YamlNode::ScalarKind::Null: return "null";
        case YamlNode::ScalarKind::Bool: return node.value == "true" ? "true" : "false";
        case YamlNode::ScalarKind::Integer:
        case YamlNode::ScalarKind::Float: return node.value;
        case YamlNode::ScalarKind::String:
            return yamlScalarNeedsQuotes(node.value) ? quoteYamlScalar(node.value) : node.value;
    }
    return "null";
}

void encodeYamlNode(std::string &out, const YamlNode &node, int indent);

void encodeYamlMapping(std::string &out, const YamlNode &node, int indent, bool inlineFirst = false)
{
    const std::string prefix(static_cast<std::size_t>(indent), ' ');
    if (node.mapping.empty()) {
        out += prefix;
        out += "{}\n";
        return;
    }
    bool first = true;
    for (const auto &entry : node.mapping) {
        if (!(first && inlineFirst)) {
            out += prefix;
        }
        if (entry.first.empty()) {
            out += "\"\"";
        } else if (yamlScalarNeedsQuotes(entry.first)) {
            out += quoteYamlScalar(entry.first);
        } else {
            out += entry.first;
        }
        out += ':';
        const YamlNode &value = entry.second;
        if (value.type == YamlNode::Type::Mapping && value.mapping.empty()) {
            out += " {}\n";
        } else if (value.type == YamlNode::Type::Sequence && value.sequence.empty()) {
            out += " []\n";
        } else if (value.type == YamlNode::Type::Mapping || value.type == YamlNode::Type::Sequence) {
            out += '\n';
            encodeYamlNode(out, value, indent + 2);
        } else {
            out += ' ';
            out += scalarYaml(value);
            out += '\n';
        }
        first = false;
    }
}

void encodeYamlSequence(std::string &out, const YamlNode &node, int indent)
{
    const std::string prefix(static_cast<std::size_t>(indent), ' ');
    if (node.sequence.empty()) {
        out += prefix;
        out += "[]\n";
        return;
    }
    for (const YamlNode &entry : node.sequence) {
        out += prefix;
        out += '-';
        if (entry.type == YamlNode::Type::Mapping) {
            if (entry.mapping.empty()) {
                out += " {}\n";
                continue;
            }
            out += ' ';
            encodeYamlMapping(out, entry, indent + 2, true);
        } else if (entry.type == YamlNode::Type::Sequence) {
            if (entry.sequence.empty()) {
                out += " []\n";
                continue;
            }
            out += '\n';
            encodeYamlSequence(out, entry, indent + 2);
        } else {
            out += ' ';
            out += scalarYaml(entry);
            out += '\n';
        }
    }
}

void encodeYamlNode(std::string &out, const YamlNode &node, int indent)
{
    if (node.type == YamlNode::Type::Mapping) {
        encodeYamlMapping(out, node, indent);
        return;
    }
    if (node.type == YamlNode::Type::Sequence) {
        encodeYamlSequence(out, node, indent);
        return;
    }
    out += std::string(static_cast<std::size_t>(indent), ' ');
    out += scalarYaml(node);
    out += '\n';
}

} // namespace

std::string encodeYaml(const YamlNode &value)
{
    std::string result;
    encodeYamlNode(result, value, 0);
    return result;
}


YamlNode parseYamlValue(const std::string &value)
{
    return parseYaml(value, "<yaml-value>");
}

} // namespace detail
} // namespace m2energetic
