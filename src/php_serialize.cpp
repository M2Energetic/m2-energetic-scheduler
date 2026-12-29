#include "php_serialize.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace m2energetic {
namespace detail {
namespace {

bool isIntegerKey(const std::string &key, long long &result)
{
    if (key.empty()) {
        return false;
    }
    std::size_t position = 0;
    bool negative = false;
    if (key[position] == '-') {
        negative = true;
        ++position;
    }
    if (position == key.size()) {
        return false;
    }
    if (key[position] == '0' && position + 1 != key.size()) {
        return false;
    }
    long long value = 0;
    for (; position < key.size(); ++position) {
        const char current = key[position];
        if (current < '0' || current > '9') {
            return false;
        }
        const int digit = current - '0';
        if (value > (std::numeric_limits<long long>::max() - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
    }
    result = negative ? -value : value;
    return true;
}

void appendString(std::string &result, const std::string &value)
{
    result += "s:";
    result += std::to_string(value.size());
    result += ":\"";
    result += value;
    result += "\";";
}

void appendInteger(std::string &result, long long value)
{
    result += "i:";
    result += std::to_string(value);
    result += ";";
}

void serializeValue(std::string &result, const YamlNode &value);

void serializeMapping(std::string &result, const YamlNode &value)
{
    std::vector<std::pair<std::string, const YamlNode *>> entries;
    entries.reserve(value.mapping.size());
    for (const auto &entry : value.mapping) {
        entries.emplace_back(entry.first, &entry.second);
    }
    std::sort(entries.begin(), entries.end(), [](const auto &left, const auto &right) {
        return left.first < right.first;
    });
    result += "a:";
    result += std::to_string(entries.size());
    result += ":{";
    for (const auto &entry : entries) {
        appendString(result, entry.first);
        serializeValue(result, *entry.second);
    }
    result.push_back('}');
}

void serializeValue(std::string &result, const YamlNode &value)
{
    switch (value.type) {
        case YamlNode::Type::Null:
            result += "N;";
            return;
        case YamlNode::Type::Sequence:
            result += "a:";
            result += std::to_string(value.sequence.size());
            result += ":{";
            for (std::size_t index = 0; index < value.sequence.size(); ++index) {
                appendInteger(result, static_cast<long long>(index));
                serializeValue(result, value.sequence[index]);
            }
            result.push_back('}');
            return;
        case YamlNode::Type::Mapping:
            serializeMapping(result, value);
            return;
        case YamlNode::Type::Scalar:
            switch (value.scalarKind) {
                case YamlNode::ScalarKind::Null:
                    result += "N;";
                    return;
                case YamlNode::ScalarKind::Bool:
                    result += value.value == "true" ? "b:1;" : "b:0;";
                    return;
                case YamlNode::ScalarKind::Integer:
                    result += "i:";
                    result += value.value;
                    result += ";";
                    return;
                case YamlNode::ScalarKind::Float:
                    result += "d:";
                    result += value.value;
                    result += ";";
                    return;
                case YamlNode::ScalarKind::String:
                    appendString(result, value.value);
                    return;
            }
    }
}

} // namespace

std::string serializePhpValue(const YamlNode &value)
{
    std::string result;
    serializeValue(result, value);
    return result;
}

} // namespace detail
} // namespace m2energetic
