#include "value_access.hpp"

#include <cstdlib>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace m2energetic {
namespace detail {
namespace {

long parseInteger(const std::string &text, const std::string &label)
{
    if (text.empty()) {
        throw std::runtime_error(label + " must be an integer");
    }
    char *end = nullptr;
    errno = 0;
    const long value = std::strtol(text.c_str(), &end, 10);
    if (errno != 0 || end == text.c_str() || *end != '\0') {
        throw std::runtime_error(label + " must be an integer");
    }
    return value;
}

} // namespace

const YamlNode *yamlField(const YamlNode *map, const char *key)
{
    if (map == nullptr || map->type != YamlNode::Type::Mapping) {
        return nullptr;
    }
    return map->find(key);
}

std::string yamlString(const YamlNode *value, const std::string &label)
{
    if (value == nullptr || value->type != YamlNode::Type::Scalar
        || value->scalarKind != YamlNode::ScalarKind::String) {
        throw std::runtime_error(label + " must be a string");
    }
    return value->value;
}

long yamlInteger(const YamlNode *value, const std::string &label)
{
    if (value == nullptr || value->type != YamlNode::Type::Scalar
        || value->scalarKind != YamlNode::ScalarKind::Integer) {
        throw std::runtime_error(label + " must be an integer");
    }
    return parseInteger(value->value, label);
}

bool yamlBoolean(const YamlNode *value, const std::string &label)
{
    if (value == nullptr || value->type != YamlNode::Type::Scalar
        || value->scalarKind != YamlNode::ScalarKind::Bool) {
        throw std::runtime_error(label + " must be a boolean");
    }
    return value->value == "true";
}

long yamlOptionalInteger(const YamlNode *map, const char *key, long defaultValue, const std::string &label)
{
    const YamlNode *value = yamlField(map, key);
    if (value == nullptr) {
        return defaultValue;
    }
    return yamlInteger(value, label + "." + key);
}

std::string yamlOptionalString(const YamlNode *map, const char *key, const std::string &defaultValue)
{
    const YamlNode *value = yamlField(map, key);
    if (value == nullptr || value->type == YamlNode::Type::Null) {
        return defaultValue;
    }
    return yamlString(value, key);
}

std::vector<long> yamlIntegerList(const YamlNode *value, const std::string &label)
{
    if (value == nullptr) {
        return {};
    }
    if (value->type != YamlNode::Type::Sequence) {
        throw std::runtime_error(label + " must be an array of integers");
    }
    std::vector<long> result;
    result.reserve(value->sequence.size());
    for (const YamlNode &entry : value->sequence) {
        const long number = yamlInteger(&entry, label + " member");
        if (number < 0) {
            throw std::runtime_error(label + " members must not be negative");
        }
        result.push_back(number);
    }
    return result;
}

std::vector<std::string> yamlStringList(const YamlNode *value, const std::string &label)
{
    if (value == nullptr) {
        return {};
    }
    if (value->type != YamlNode::Type::Sequence) {
        throw std::runtime_error(label + " must be an array of strings");
    }
    std::vector<std::string> result;
    result.reserve(value->sequence.size());
    for (const YamlNode &entry : value->sequence) {
        result.push_back(yamlString(&entry, label + " member"));
    }
    return result;
}

InputMap yamlMetadataValueMap(const YamlNode *value, const std::string &label)
{
    if (value == nullptr) {
        return {};
    }
    if (value->type != YamlNode::Type::Sequence) {
        throw std::runtime_error(label + " must be an array of metadata values");
    }
    InputMap result;
    for (const YamlNode &entry : value->sequence) {
        if (entry.type != YamlNode::Type::Mapping) {
            throw std::runtime_error(label + " member must be a map");
        }
        MetadataValue metadata;
        metadata.name = yamlString(yamlField(&entry, "name"), label + " name");
        const YamlNode *metadataValue = yamlField(&entry, "value");
        if (metadataValue == nullptr) {
            throw std::runtime_error(label + " member has no value");
        }
        metadata.type = yamlScalarType(metadataValue);
        metadata.value = yamlScalarText(metadataValue);
        if (metadataValue->type == YamlNode::Type::Sequence) {
            metadata.arrayValues.reserve(metadataValue->sequence.size());
            for (const YamlNode &member : metadataValue->sequence) {
                const std::string memberType = yamlScalarType(&member);
                if (memberType == "null") {
                    metadata.arrayValues.emplace_back(std::nullopt);
                } else if (memberType == "bool"
                    || memberType == "integer"
                    || memberType == "float"
                    || memberType == "string") {
                    metadata.arrayValues.emplace_back(yamlScalarText(&member));
                } else {
                    throw std::runtime_error(label + " array members must be scalar or null");
                }
            }
        }
        if (!result.emplace(metadata.name, std::move(metadata)).second) {
            throw std::runtime_error(label + ": duplicate input " + metadata.name);
        }
    }
    return result;
}

std::string yamlScalarType(const YamlNode *value)
{
    if (value == nullptr) {
        return "missing";
    }
    if (value->type == YamlNode::Type::Null) {
        return "null";
    }
    if (value->type == YamlNode::Type::Sequence || value->type == YamlNode::Type::Mapping) {
        return "array";
    }
    switch (value->scalarKind) {
        case YamlNode::ScalarKind::Null: return "null";
        case YamlNode::ScalarKind::Bool: return "bool";
        case YamlNode::ScalarKind::Integer: return "integer";
        case YamlNode::ScalarKind::Float: return "float";
        case YamlNode::ScalarKind::String: return "string";
    }
    return "unsupported";
}

std::string yamlScalarText(const YamlNode *value)
{
    if (value == nullptr) {
        return "";
    }
    if (value->type == YamlNode::Type::Null) {
        return "null";
    }
    if (value->type == YamlNode::Type::Sequence || value->type == YamlNode::Type::Mapping) {
        return "array";
    }
    if (value->scalarKind == YamlNode::ScalarKind::Float) {
        std::ostringstream output;
        output.precision(std::numeric_limits<double>::max_digits10);
        output << std::stod(value->value);
        return output.str();
    }
    return value->value;
}

} // namespace detail
} // namespace m2energetic
