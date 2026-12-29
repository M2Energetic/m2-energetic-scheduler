#include "cache.hpp"

#include "hash.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <stdexcept>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <limits>

namespace m2energetic {
namespace detail {
namespace {

bool isIntegerString(const std::string &value)
{
    if (value.empty()) {
        return false;
    }
    std::size_t position = value.front() == '-' ? 1 : 0;
    if (position == value.size()) {
        return false;
    }
    for (; position < value.size(); ++position) {
        if (value[position] < '0' || value[position] > '9') {
            return false;
        }
    }
    return true;
}

std::string phpCacheFloatValue(double value)
{
    if (std::isnan(value)) return "NAN";
    if (std::isinf(value)) return value > 0 ? "INF" : "-INF";
    std::ostringstream output;
    output << std::setprecision(14) << std::uppercase << value;
    std::string text = output.str();
    if (isIntegerString(text)) {
        const long long integer = static_cast<long long>(value);
        return std::to_string(integer);
    }
    const std::size_t exponentPosition = text.find('E');
    if (exponentPosition != std::string::npos) {
        std::string mantissa = text.substr(0, exponentPosition);
        if (mantissa.find('.') == std::string::npos) {
            mantissa += ".0";
        }
        const std::string exponent = text.substr(exponentPosition + 1);
        std::string sign;
        std::string digits = exponent;
        if (!digits.empty() && (digits[0] == '+' || digits[0] == '-')) {
            sign = digits.substr(0, 1);
            digits.erase(digits.begin());
        }
        const std::size_t firstNonZero = digits.find_first_not_of('0');
        digits = firstNonZero == std::string::npos ? "0" : digits.substr(firstNonZero);
        return mantissa + "E" + sign + digits;
    }
    return text;
}

YamlNode scalarNode(const std::string &value, YamlNode::ScalarKind kind = YamlNode::ScalarKind::String)
{
    YamlNode node;
    node.type = YamlNode::Type::Scalar;
    node.scalarKind = kind;
    node.value = value;
    return node;
}

YamlNode nullableScalar(const std::optional<std::string> &value)
{
    if (!value.has_value()) {
        YamlNode node;
        node.type = YamlNode::Type::Null;
        return node;
    }
    return scalarNode(*value);
}

YamlNode stringList(const std::vector<std::string> &values)
{
    YamlNode node;
    node.type = YamlNode::Type::Sequence;
    node.sequence.reserve(values.size());
    for (const std::string &value : values) {
        node.sequence.push_back(scalarNode(value));
    }
    return node;
}

YamlNode assocRow(const CachedSqlResult &result, const std::vector<std::optional<std::string>> &row)
{
    YamlNode node;
    node.type = YamlNode::Type::Mapping;
    std::vector<std::string> seen;
    const std::size_t count = std::min(result.columns.size(), row.size());
    for (std::size_t index = 0; index < count; ++index) {
        const std::string &column = result.columns[index];
        if (std::find(seen.begin(), seen.end(), column) != seen.end()) {
            continue;
        }
        seen.push_back(column);
        node.mapping.emplace_back(column, nullableScalar(row[index]));
    }
    return node;
}

std::size_t columnIndex(const CachedSqlResult &result, const std::string &name, const std::string &label)
{
    const auto found = std::find(result.columns.begin(), result.columns.end(), name);
    if (found == result.columns.end()) {
        throw std::runtime_error(label + " column " + name + " is missing from the cached result");
    }
    return static_cast<std::size_t>(std::distance(result.columns.begin(), found));
}

} // namespace

std::string jsonEncodeBindEntries(const std::vector<std::string> &entries)
{
    std::string result = "[";
    for (std::size_t index = 0; index < entries.size(); ++index) {
        if (index != 0) {
            result.push_back(',');
        }
        const std::string &entry = entries[index];
        result.push_back('"');
        static const char hex[] = "0123456789abcdef";
        for (unsigned char character : entry) {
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
    result.push_back(']');
    return result;
}

std::string phpCacheBindString(const SqlValue &value)
{
    switch (value.type) {
        case SqlValue::Type::Null:
            return "";
        case SqlValue::Type::Boolean:
            return value.scalar == "1" || value.scalar == "true" ? "1" : "";
        case SqlValue::Type::List:
            return "Array";
        case SqlValue::Type::Number:
        case SqlValue::Type::String:
            if (isIntegerString(value.scalar)) {
                long long integer = 0;
                const char *begin = value.scalar.data();
                const char *end = begin + value.scalar.size();
                const auto parsed = std::from_chars(begin, end, integer);
                if (parsed.ec == std::errc() && parsed.ptr == end) {
                    return std::to_string(integer);
                }
                if (parsed.ec == std::errc::result_out_of_range) {
                    return value.scalar.front() == '-'
                        ? std::to_string(std::numeric_limits<long long>::min())
                        : std::to_string(std::numeric_limits<long long>::max());
                }
            }
            if (value.type == SqlValue::Type::Number && value.floatValue) {
                return phpCacheFloatValue(std::strtod(value.scalar.c_str(), nullptr));
            }
            return value.scalar;
    }
    return {};
}

std::string buildQueryCacheId(
    const std::string &sessionId,
    const std::string &hashAlgorithm,
    const RenderedScheduleQuery &query)
{
    const SqlCacheIdParts parts = buildSqlCacheIdParts(query, phpCacheBindString);
    if (!parts.cacheable) {
        return {};
    }
    const std::string bindJson = jsonEncodeBindEntries(parts.bindEntries);
    if (bindJson.empty()) {
        return {};
    }
    std::string result = hashStringHex(sessionId + parts.normalizedSql + bindJson, hashAlgorithm);
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char character) {
        return static_cast<char>(std::toupper(character));
    });
    return result;
}

YamlNode buildCachedSqlValue(const CachedSqlResult &result)
{
    const std::string resultType = result.resultType.empty() ? "fetchAll" : result.resultType;
    YamlNode node;
    if (resultType == "fetchOne") {
        if (result.rows.empty()) {
            return scalarNode("__CACHED_FALSE__");
        }
        const std::size_t index = columnIndex(result, result.allColumns.front(), "fetchOne");
        return nullableScalar(result.rows.front()[index]);
    }
    if (resultType == "fetchCol") {
        node.type = YamlNode::Type::Sequence;
        const std::size_t index = columnIndex(result, result.allColumns.front(), "fetchCol");
        for (const auto &row : result.rows) {
            if (row.size() > index) {
                node.sequence.push_back(nullableScalar(row[index]));
            }
        }
        return node;
    }
    if (resultType == "fetchPairs") {
        node.type = YamlNode::Type::Mapping;
        const std::size_t keyIndex = columnIndex(result, result.allColumns[0], "fetchPairs");
        const std::size_t valueIndex = columnIndex(result, result.allColumns[1], "fetchPairs");
        for (const auto &row : result.rows) {
            if (row.size() <= std::max(keyIndex, valueIndex)) {
                continue;
            }
            const std::string key = row[keyIndex].value_or("");
            bool replaced = false;
            for (auto &entry : node.mapping) {
                if (entry.first == key) {
                    entry.second = nullableScalar(row[valueIndex]);
                    replaced = true;
                    break;
                }
            }
            if (!replaced) {
                node.mapping.emplace_back(key, nullableScalar(row[valueIndex]));
            }
        }
        return node;
    }
    if (resultType == "fetchRow") {
        if (result.rows.empty()) {
            return scalarNode("__CACHED_FALSE__");
        }
        return assocRow(result, result.rows.front());
    }
    if (resultType == "fetchAssoc") {
        node.type = YamlNode::Type::Mapping;
        for (const auto &row : result.rows) {
            if (row.empty()) {
                continue;
            }
            const std::string key = row.front().value_or("");
            YamlNode value = assocRow(result, row);
            bool replaced = false;
            for (auto &entry : node.mapping) {
                if (entry.first == key) {
                    entry.second = std::move(value);
                    replaced = true;
                    break;
                }
            }
            if (!replaced) {
                node.mapping.emplace_back(key, std::move(value));
            }
        }
        return node;
    }
    node.type = YamlNode::Type::Sequence;
    for (const auto &row : result.rows) {
        node.sequence.push_back(assocRow(result, row));
    }
    return node;
}

YamlNode buildResultColumnValues(const CachedSqlResult &result)
{
    YamlNode node;
    node.type = YamlNode::Type::Mapping;
    std::vector<std::string> columns;
    for (const std::string &column : result.columns) {
        if (std::find(columns.begin(), columns.end(), column) == columns.end()) {
            columns.push_back(column);
        }
    }
    for (const std::string &column : columns) {
        const auto found = std::find(result.columns.begin(), result.columns.end(), column);
        if (found == result.columns.end()) {
            continue;
        }
        const std::size_t index = static_cast<std::size_t>(
            std::distance(result.columns.begin(), found));
        YamlNode values;
        values.type = YamlNode::Type::Sequence;
        for (const auto &row : result.rows) {
            values.sequence.push_back(index < row.size()
                ? nullableScalar(row[index])
                : YamlNode{});
        }
        node.mapping.emplace_back(column, std::move(values));
    }
    return node;
}

} // namespace detail
} // namespace m2energetic
