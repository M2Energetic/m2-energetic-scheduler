#include "php_serialize.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

using namespace m2energetic::detail;

void assertTrue(bool value, const std::string &message)
{
    if (!value) {
        throw std::runtime_error(message);
    }
}

YamlNode scalar(const std::string &value, YamlNode::ScalarKind kind = YamlNode::ScalarKind::String)
{
    YamlNode node;
    node.type = YamlNode::Type::Scalar;
    node.scalarKind = kind;
    node.value = value;
    return node;
}

YamlNode mapping(std::vector<std::pair<std::string, YamlNode>> entries)
{
    YamlNode node;
    node.type = YamlNode::Type::Mapping;
    node.mapping = std::move(entries);
    return node;
}

void testScalars()
{
    assertTrue(serializePhpValue(YamlNode{}) == "N;", "null serialization");
    assertTrue(serializePhpValue(scalar("true", YamlNode::ScalarKind::Bool)) == "b:1;", "true serialization");
    assertTrue(serializePhpValue(scalar("false", YamlNode::ScalarKind::Bool)) == "b:0;", "false serialization");
    assertTrue(serializePhpValue(scalar("42", YamlNode::ScalarKind::Integer)) == "i:42;", "integer serialization");
    assertTrue(serializePhpValue(scalar("1.5", YamlNode::ScalarKind::Float)) == "d:1.5;", "float serialization");
    assertTrue(serializePhpValue(scalar("abc")) == "s:3:\"abc\";", "string serialization");
}

void testArraysAndMappings()
{
    YamlNode array;
    array.type = YamlNode::Type::Sequence;
    array.sequence = {scalar("one"), scalar("two")};
    assertTrue(serializePhpValue(array) == "a:2:{i:0;s:3:\"one\";i:1;s:3:\"two\";}", "sequence serialization");

    YamlNode map = mapping({
        {"10", scalar("ten")},
        {"2", scalar("two")},
        {"alpha", scalar("a")},
        {"__no_more_data__", scalar("true", YamlNode::ScalarKind::Bool)},
    });
    const std::string serialized = serializePhpValue(map);
    assertTrue(serialized == "a:4:{s:2:\"10\";s:3:\"ten\";s:1:\"2\";s:3:\"two\";s:16:\"__no_more_data__\";b:1;s:5:\"alpha\";s:1:\"a\";}",
        "mapping key ordering and serialization: " + serialized);
}

} // namespace

int main()
{
    try {
        testScalars();
        testArraysAndMappings();
    } catch (const std::exception &exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "M2EnergeticScheduler PHP serialization tests passed\n";
    return EXIT_SUCCESS;
}
