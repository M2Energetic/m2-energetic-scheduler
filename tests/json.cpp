#include "json.hpp"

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

void testObjectsArraysAndScalars()
{
    const YamlNode value = parseJson(
        R"({"message_type":"trigger","n":123,"f":1.5,"t":true,"z":null,"a":[1,"x",false],"o":{"k":"v"}})");
    assertTrue(value.type == YamlNode::Type::Mapping, "JSON root must be a mapping");
    assertTrue(value.find("message_type") != nullptr && value.find("message_type")->value == "trigger", "JSON string");
    assertTrue(value.find("n")->scalarKind == YamlNode::ScalarKind::Integer, "JSON integer");
    assertTrue(value.find("f")->scalarKind == YamlNode::ScalarKind::Float, "JSON float");
    assertTrue(value.find("t")->scalarKind == YamlNode::ScalarKind::Bool, "JSON bool");
    assertTrue(value.find("z")->type == YamlNode::Type::Null, "JSON null");
    assertTrue(value.find("a")->sequence.size() == 3, "JSON array");
    assertTrue(value.find("o")->find("k")->value == "v", "JSON nested object");
}

void testEscapesAndEncoding()
{
    const YamlNode value = parseJson(R"({"x":"a\nb\t\"c\"","u":"\u20ac","pair":"\ud83d\ude00"})");
    assertTrue(value.find("x")->value == "a\nb\t\"c\"", "JSON escape decoding");
    assertTrue(value.find("u")->value == "\xe2\x82\xac", "JSON unicode escape decoding");
    assertTrue(value.find("pair")->value == "\xf0\x9f\x98\x80", "JSON surrogate pair decoding");
    const std::string encoded = encodeJson(value);
    const YamlNode roundTrip = parseJson(encoded);
    assertTrue(roundTrip.find("x")->value == value.find("x")->value, "JSON string round trip");
    assertTrue(roundTrip.find("u")->value == value.find("u")->value, "JSON unicode round trip");
}

void testInvalidJson()
{
    bool failed = false;
    try {
        parseJson("{");
    } catch (const std::runtime_error &) {
        failed = true;
    }
    assertTrue(failed, "invalid JSON must be rejected");
}

} // namespace

int main()
{
    try {
        testObjectsArraysAndScalars();
        testEscapesAndEncoding();
        testInvalidJson();
    } catch (const std::exception &exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "M2EnergeticScheduler JSON tests passed\n";
    return EXIT_SUCCESS;
}
