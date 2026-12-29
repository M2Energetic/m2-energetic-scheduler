#include "sql_template.hpp"

#include "text.hpp"

#include <algorithm>
#include <cstddef>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

namespace m2energetic {
namespace detail {

void addPlaceholderToken(
    std::unordered_map<std::string, Placeholder> &lookup,
    const Placeholder &placeholder,
    const std::string &token
)
{
    auto found = lookup.find(token);
    if (found != lookup.end()) {
        const Placeholder &previous = found->second;
        if (previous.type != placeholder.type || previous.name != placeholder.name
            || previous.index != placeholder.index || previous.row != placeholder.row
            || previous.depth != placeholder.depth || previous.column != placeholder.column
            || previous.segmentColumn != placeholder.segmentColumn
            || previous.literalType != placeholder.literalType
            || previous.segmentValueType != placeholder.segmentValueType
            || previous.segmentValue != placeholder.segmentValue) {
            throw std::runtime_error("conflicting descriptors for placeholder " + token);
        }
        return;
    }

    Placeholder copy = placeholder;
    copy.token = token;
    lookup.emplace(token, std::move(copy));
}

std::unordered_map<std::string, Placeholder> parsePlaceholders(
    const YamlNode *value,
    std::vector<Placeholder> &placeholders,
    long queryIndex
)
{
    if (value == nullptr || value->type != YamlNode::Type::Sequence) {
        throw std::runtime_error("query " + std::to_string(queryIndex) + ": placeholders must be an array");
    }

    std::unordered_map<std::string, Placeholder> lookup;
    for (const YamlNode &entry : value->sequence) {
        if (entry.type != YamlNode::Type::Mapping) {
            throw std::runtime_error("query " + std::to_string(queryIndex) + ": placeholder descriptor must be a map");
        }

        Placeholder placeholder;
        placeholder.token = yamlString(yamlField(&entry, "placeholder"), "placeholder token");
        placeholder.type = yamlString(yamlField(&entry, "type"), "placeholder type");
        placeholder.name = yamlOptionalString(&entry, "name", "");
        placeholder.column = yamlOptionalString(&entry, "column", "");
        placeholder.segmentColumn = yamlOptionalString(&entry, "segment_column", "");
        placeholder.literalType = yamlOptionalString(&entry, "literal_type", "");
        const YamlNode *segmentValue = yamlField(&entry, "segment_value");
        placeholder.segmentValueType = yamlScalarType(segmentValue);
        placeholder.segmentValue = yamlScalarText(segmentValue);
        placeholder.index = yamlOptionalInteger(&entry, "index", 0, "placeholder");
        placeholder.row = yamlOptionalInteger(&entry, "row", 0, "placeholder");
        placeholder.depth = yamlOptionalInteger(&entry, "depth", -1, "placeholder");

        if (placeholder.token.size() < 4 || placeholder.token.compare(0, 2, "%[") != 0
            || placeholder.token.back() != ']' || placeholder.token.find(']') != placeholder.token.size() - 1) {
            throw std::runtime_error("query " + std::to_string(queryIndex) + ": invalid placeholder token " + placeholder.token);
        }
        if (placeholder.index < 0 || placeholder.row < 0 || placeholder.depth < -1) {
            throw std::runtime_error("query " + std::to_string(queryIndex) + ": placeholder coordinates must not be negative");
        }

        if (placeholder.type == "input") {
            if (placeholder.name.empty()) {
                throw std::runtime_error("query " + std::to_string(queryIndex) + ": input placeholder name is empty");
            }
        } else if (placeholder.type == "iterator_row") {
            if (placeholder.depth < 0 || placeholder.column.empty()) {
                throw std::runtime_error("query " + std::to_string(queryIndex) + ": iterator_row requires depth and column");
            }
        } else if (placeholder.type == "row" || placeholder.type == "rows" || placeholder.type == "driver") {
            if (placeholder.column.empty()) {
                throw std::runtime_error("query " + std::to_string(queryIndex) + ": row placeholder column is empty");
            }
        } else if (placeholder.type == "segment") {
            if (placeholder.column.empty() || placeholder.segmentColumn.empty()) {
                throw std::runtime_error("query " + std::to_string(queryIndex) + ": segment placeholder requires columns");
            }
        } else {
            throw std::runtime_error("query " + std::to_string(queryIndex) + ": unsupported placeholder type " + placeholder.type);
        }

        placeholders.push_back(placeholder);
        std::string baseToken = placeholder.token;
        const std::string rawSuffix = "|raw]";
        if (baseToken.size() >= rawSuffix.size()
            && baseToken.compare(baseToken.size() - rawSuffix.size(), rawSuffix.size(), rawSuffix) == 0) {
            baseToken.replace(baseToken.size() - rawSuffix.size(), rawSuffix.size(), "]");
        }
        addPlaceholderToken(lookup, placeholder, baseToken);
        addPlaceholderToken(lookup, placeholder, baseToken.substr(0, baseToken.size() - 1) + "|raw]");
    }

    return lookup;
}

std::pair<std::size_t, bool> quotedSpan(const std::string &sql, std::size_t offset, char quote)
{
    for (std::size_t position = offset + 1; position < sql.size(); ++position) {
        if (startsWith(sql, position, "%[")) {
            const std::size_t end = sql.find(']', position + 2);
            if (end != std::string::npos) {
                position = end;
                continue;
            }
        }
        if (sql[position] == '\\' && position + 1 < sql.size()) {
            ++position;
            continue;
        }
        if (sql[position] == quote) {
            if (position + 1 < sql.size() && sql[position + 1] == quote) {
                ++position;
                continue;
            }
            return {position, true};
        }
    }
    return {sql.size(), false};
}

bool bindNameCharacter(unsigned char value)
{
    return (value >= 'a' && value <= 'z')
        || (value >= 'A' && value <= 'Z')
        || (value >= '0' && value <= '9')
        || value == '_' || value == '$' || value >= 0x80;
}

void scanSqlRange(
    const std::string &sql,
    std::size_t begin,
    std::size_t end,
    bool quoted,
    const std::unordered_map<std::string, Placeholder> &placeholders,
    const std::set<std::string> &bindNames,
    std::vector<CompiledSqlToken> &tokens,
    long queryIndex
)
{
    for (std::size_t position = begin; position < end;) {
        if (!quoted && startsWith(sql, position, "/*")) {
            const std::size_t commentEnd = sql.find("*/", position + 2);
            if (commentEnd == std::string::npos || commentEnd + 2 >= end) {
                return;
            }
            position = commentEnd + 2;
            continue;
        }
        if (!quoted && (sql[position] == '#' ||
            (startsWith(sql, position, "--") &&
                (position + 2 == end || static_cast<unsigned char>(sql[position + 2]) <= ' ')))) {
            const std::size_t lineEnd = sql.find_first_of("\r\n", position);
            if (lineEnd == std::string::npos || lineEnd >= end) {
                return;
            }
            position = lineEnd + 1;
            continue;
        }
        if (!quoted && (sql[position] == '\'' || sql[position] == '"' || sql[position] == '`')) {
            const char quote = sql[position];
            const auto span = quotedSpan(sql, position, quote);
            const std::size_t closing = span.first;
            if (span.second && quote != '`' && closing > position + 1) {
                scanSqlRange(sql, position + 1, std::min(closing, end), true,
                    placeholders, bindNames, tokens, queryIndex);
            }
            position = span.second && closing < end ? closing + 1 : end;
            continue;
        }
        if (startsWith(sql, position, "%[")) {
            const std::size_t closing = sql.find(']', position + 2);
            if (closing == std::string::npos || closing >= end) {
                throw std::runtime_error("query " + std::to_string(queryIndex) + ": unterminated placeholder");
            }
            const std::string rawToken = sql.substr(position, closing - position + 1);
            if (placeholders.find(rawToken) == placeholders.end()) {
                throw std::runtime_error("query " + std::to_string(queryIndex) + ": unresolved placeholder " + rawToken);
            }
            const std::string tokenValue = sql.substr(position, closing - position + 1);
            CompiledSqlToken compiledToken;
            compiledToken.offset = position;
            compiledToken.length = closing - position + 1;
            compiledToken.token = tokenValue;
            compiledToken.raw = tokenValue.size() >= 6 && tokenValue.compare(tokenValue.size() - 6, 6, "|raw]") == 0;
            tokens.push_back(std::move(compiledToken));
            position = closing + 1;
            continue;
        }
        if (!quoted && sql[position] == ':' && position + 1 < end
            && bindNameCharacter(static_cast<unsigned char>(sql[position + 1]))
            && (position == begin || (!bindNameCharacter(static_cast<unsigned char>(sql[position - 1])) && sql[position - 1] != ':'))) {
            std::size_t bindEnd = position + 2;
            while (bindEnd < end && bindNameCharacter(static_cast<unsigned char>(sql[bindEnd]))) {
                ++bindEnd;
            }
            const std::string name = sql.substr(position + 1, bindEnd - position - 1);
            if (bindNames.find(name) == bindNames.end()) {
                throw std::runtime_error("query " + std::to_string(queryIndex) + ": descriptor for named bind :" + name + " not found");
            }
            position = bindEnd;
            continue;
        }
        ++position;
    }
}

} // namespace detail
} // namespace m2energetic
