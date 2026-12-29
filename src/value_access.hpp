#pragma once

#include "snapshot.hpp"
#include "yaml.hpp"

#include <string>
#include <vector>

namespace m2energetic {
namespace detail {

const YamlNode *yamlField(const YamlNode *map, const char *key);
std::string yamlString(const YamlNode *value, const std::string &label);
long yamlInteger(const YamlNode *value, const std::string &label);
bool yamlBoolean(const YamlNode *value, const std::string &label);
std::string yamlScalarType(const YamlNode *value);
std::string yamlScalarText(const YamlNode *value);
long yamlOptionalInteger(const YamlNode *map, const char *key, long defaultValue, const std::string &label);
std::string yamlOptionalString(const YamlNode *map, const char *key, const std::string &defaultValue);
std::vector<long> yamlIntegerList(const YamlNode *value, const std::string &label);
std::vector<std::string> yamlStringList(const YamlNode *value, const std::string &label);
InputMap yamlMetadataValueMap(const YamlNode *value, const std::string &label);

} // namespace detail
} // namespace m2energetic
