#include "yaml.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void assertTrue(bool value, const std::string &message)
{
    if (!value) {
        throw std::runtime_error(message);
    }
}

void testMappingSequenceAndFlow()
{
    const std::string source =
        "root:\n"
        "  name: value\n"
        "  list:\n"
        "  - one\n"
        "  - two\n"
        "  flow_list: ['a', 'b']\n"
        "  flow_map: {}\n"
        "  folded: >-\n"
        "    SELECT 1\n"
        "    FROM table\n"
        "  literal: !sql |-\n"
        "    SELECT `x`\n"
        "    FROM `table`\n";
    const auto root = m2energetic::detail::parseYaml(source);
    const auto *mapping = root.find("root");
    assertTrue(mapping != nullptr && mapping->find("name") != nullptr, "root mapping");
    assertTrue(mapping->find("name")->value == "value", "mapping scalar");
    assertTrue(mapping->find("list")->sequence.size() == 2, "sequence values");
    assertTrue(mapping->find("flow_list")->sequence.size() == 2, "flow sequence");
    assertTrue(mapping->find("flow_map")->type == m2energetic::detail::YamlNode::Type::Mapping,
        "empty flow mapping");
    assertTrue(mapping->find("folded")->value == "SELECT 1 FROM table", "folded block scalar");
    assertTrue(mapping->find("literal")->value == "SELECT `x`\nFROM `table`", "literal block scalar");
}

void testQuotedEscapes()
{
    const std::string source =
        "quoted: \"line\\nnext\\tvalue\"\n"
        "single: 'it''s value'\n";
    const auto root = m2energetic::detail::parseYaml(source);
    assertTrue(root.find("quoted")->value == "line\nnext\tvalue", "double quoted escapes");
    assertTrue(root.find("single")->value == "it's value", "single quoted escape");
}

void testEncodeRoundTrip()
{
    using m2energetic::detail::YamlNode;
    YamlNode root;
    root.type = YamlNode::Type::Mapping;
    YamlNode rows;
    rows.type = YamlNode::Type::Sequence;
    YamlNode row;
    row.type = YamlNode::Type::Mapping;
    YamlNode value;
    value.type = YamlNode::Type::Scalar;
    value.scalarKind = YamlNode::ScalarKind::Integer;
    value.value = "7";
    row.mapping.emplace_back("COUNT(*)", value);
    row.mapping.emplace_back("empty", YamlNode{});
    YamlNode emptyList;
    emptyList.type = YamlNode::Type::Sequence;
    row.mapping.emplace_back("none", emptyList);
    rows.sequence.push_back(row);
    root.mapping.emplace_back("rows", rows);

    const std::string encoded = m2energetic::detail::encodeYaml(root);
    const auto reparsed = m2energetic::detail::parseYaml(encoded);
    const auto *reparsedRows = reparsed.find("rows");
    assertTrue(reparsedRows != nullptr && reparsedRows->sequence.size() == 1, "encoded rows");
    const YamlNode &reparsedRow = reparsedRows->sequence.front();
    assertTrue(reparsedRow.find("COUNT(*)") != nullptr && reparsedRow.find("COUNT(*)")->value == "7",
        "encoded quoted mapping key");
    assertTrue(reparsedRow.find("none") != nullptr
            && reparsedRow.find("none")->type == YamlNode::Type::Sequence,
        "encoded empty sequence");
}

void testParseFlowDocument()
{
    const auto root = m2energetic::detail::parseYaml("[]");
    assertTrue(root.type == m2energetic::detail::YamlNode::Type::Sequence, "flow sequence document");
}

} // namespace

int main()
{
    try {
        testMappingSequenceAndFlow();
        testQuotedEscapes();
        testEncodeRoundTrip();
        testParseFlowDocument();
    } catch (const std::exception &exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "M2EnergeticScheduler YAML parser tests passed\n";
    return EXIT_SUCCESS;
}
