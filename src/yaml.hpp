#pragma once

#include <string>
#include <vector>

namespace m2energetic {
namespace detail {

struct YamlNode {
    enum class Type {
        Null,
        Scalar,
        Sequence,
        Mapping,
    };

    enum class ScalarKind {
        Null,
        Bool,
        Integer,
        Float,
        String,
    };

    Type type = Type::Null;
    ScalarKind scalarKind = ScalarKind::Null;
    std::string value;
    std::vector<YamlNode> sequence;
    std::vector<std::pair<std::string, YamlNode>> mapping;

    const YamlNode *find(const std::string &key) const;
    YamlNode *find(const std::string &key);
    bool hasKey(const std::string &key) const;
};

YamlNode parseYamlFile(const std::string &path);
YamlNode parseYaml(const std::string &source, const std::string &path = "<yaml>");
std::string encodeYaml(const YamlNode &value);
YamlNode parseYamlValue(const std::string &value);

} // namespace detail
} // namespace m2energetic
