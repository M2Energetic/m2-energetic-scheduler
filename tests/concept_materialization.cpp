#include "concept_materializer.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void assertTrue(bool value, const std::string &message)
{
    if (!value) {
        throw std::runtime_error(message);
    }
}

m2energetic::detail::CompiledConcept concept(
    const std::string &tableName,
    const std::string &columnName,
    const std::string &sql,
    const std::vector<std::string> &bindVariables)
{
    m2energetic::detail::CompiledConcept result;
    result.tableName = tableName;
    result.columnName = columnName;
    result.sqlTemplate = sql;
    result.bindVariables = bindVariables;
    result.resultType = "single";
    return result;
}

void testRenderingUsesPreparedBindingsAndPreservesQuotedText()
{
    using namespace m2energetic::detail;
    const CompiledConcept source = concept(
        "any",
        "current_product_id",
        "SELECT * FROM `%[table_prefix]catalog_product_entity` "
        "WHERE store_id=:current_store_id AND note=':current_store_id' "
        "AND product_id=:current_product_id",
        {"current_store_id", "current_product_id"});
    RuntimeInputMap overrides;
    overrides.emplace("any.current_store_id", std::optional<std::string>("4"));
    overrides.emplace("any.entity_id.current_product", std::optional<std::string>("91"));

    const RenderedConceptQuery rendered = renderConceptQuery(source, overrides, "mage_");
    assertTrue(
        rendered.sql == "SELECT * FROM `mage_catalog_product_entity` "
            "WHERE store_id=? AND note=':current_store_id' AND product_id=?",
        "concept SQL must replace only table prefix and named parameters outside quotes");
    assertTrue(rendered.bindValues.size() == 2, "each named bind occurrence must have one bound value");
    assertTrue(rendered.bindValues[0] == std::optional<std::string>("4"), "store bind must use the context override");
    assertTrue(rendered.bindValues[1] == std::optional<std::string>("91"), "product bind must use the context override");
}

void testInvalidConceptBindingsFailBeforeDatabaseAccess()
{
    using namespace m2energetic::detail;
    RuntimeInputMap overrides;
    overrides.emplace("any.current_store_id", std::optional<std::string>("4"));

    bool undeclaredRejected = false;
    try {
        renderConceptQuery(
            concept("any", "store_id", "SELECT :current_store_id", {}),
            overrides,
            "");
    } catch (const std::runtime_error &) {
        undeclaredRejected = true;
    }
    assertTrue(undeclaredRejected, "undeclared bind variables must be rejected");

    bool missingRejected = false;
    try {
        renderConceptQuery(
            concept("any", "customer_id", "SELECT :current_customer_id", {"current_customer_id"}),
            overrides,
            "");
    } catch (const std::runtime_error &) {
        missingRejected = true;
    }
    assertTrue(missingRejected, "missing bind inputs must be rejected");

    bool unsafePrefixRejected = false;
    try {
        renderConceptQuery(
            concept("any", "value", "SELECT %[table_prefix]value", {}),
            overrides,
            "x` OR 1=1 --");
    } catch (const std::runtime_error &) {
        unsafePrefixRejected = true;
    }
    assertTrue(unsafePrefixRejected, "unsafe table prefixes must be rejected");
}

void testOnlyUsedAndNotOverriddenConceptsAreMaterialized()
{
    using namespace m2energetic::detail;
    CompiledSchedule schedule;
    schedule.inputs.emplace("any.current_store_id", MetadataValue{"any.current_store_id", "string", "1"});
    schedule.concepts.push_back(concept("any", "unused", "SELECT 1", {}));
    schedule.concepts.push_back(concept("any", "current_store_id", "SELECT 1", {}));

    RuntimeInputMap overrides;
    overrides.emplace("any.current_store_id", std::optional<std::string>("7"));
    const RuntimeInputMap materialized = materializeConceptInputs(
        schedule,
        overrides,
        "",
        "",
        4,
        std::chrono::seconds(1));
    assertTrue(materialized.empty(), "unused or overridden concept values must not execute");
}

} // namespace

int main()
{
    try {
        testRenderingUsesPreparedBindingsAndPreservesQuotedText();
        testInvalidConceptBindingsFailBeforeDatabaseAccess();
        testOnlyUsedAndNotOverriddenConceptsAreMaterialized();
    } catch (const std::exception &exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }

    std::cout << "M2EnergeticScheduler concept materialization tests passed\n";
    return EXIT_SUCCESS;
}
