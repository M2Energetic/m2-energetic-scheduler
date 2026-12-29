#include "product_context.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void assertTrue(bool condition, const std::string &message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

const m2energetic::detail::RuntimeInputValue &input(
    const m2energetic::detail::RuntimeInputMap &inputs,
    const std::string &name)
{
    const auto found = inputs.find(name);
    if (found == inputs.end()) {
        throw std::runtime_error("missing runtime override: " + name);
    }
    return found->second;
}

void testSystemAndCurrentProductOverrides()
{
    using namespace m2energetic::detail;
    RuntimeInputMap inputs;
    SystemEntitiesData systemEntities;
    systemEntities.rootCategoryId = 2;
    systemEntities.attributes.product["manufacturer"] = 83;
    systemEntities.attributes.usedInProductListingAttributesIdsPerBackend["decimal"] = {"77", "90"};
    systemEntities.attributes.usedInProductListingDecimalAttributesWithoutPriceIds = {"90"};
    applySystemEntityOverrides(inputs, systemEntities);
    assertTrue(
        std::get<std::optional<std::string>>(input(inputs, "any.category_id.default_root"))
            == std::optional<std::string>("2"),
        "root category must be passed as a scalar override");

    CurrentProductData product;
    product.entityId = 1234;
    product.productType = "configurable";
    product.sku = "sample-configurable";
    product.attributesIdsPerBackend = {
        {"decimal", {"77", "78"}},
        {"int", {"83", "97"}},
    };
    product.attributeOptionIds["135"] = {"9", "16"};
    product.configurableSwatchOptionIds = {"166", "49", "50"};
    product.manufacturerAttributeOptionId = 7;
    product.categoriesIds = {12, 15};
    product.categoriesPaths[12] = {"12"};
    product.categoriesPaths[15] = {"12", "15"};
    applyCurrentProductOverrides(inputs, product);

    assertTrue(
        std::get<std::optional<std::string>>(input(inputs, "any.entity_id.current_product"))
            == std::optional<std::string>("1234"),
        "current product entity ID must be passed as a scalar override");
    assertTrue(
        std::get<std::vector<std::optional<std::string>>>(
            input(inputs, "any.attributes_ids.current_product_decimal_attributes_ids"))
            == std::vector<std::optional<std::string>>({"77", "78"}),
        "backend attribute IDs must preserve their ordered values");
    assertTrue(
        std::get<std::vector<std::optional<std::string>>>(
            input(inputs, "any.option_ids.current_product_configurable_swatch_option_ids"))
            == std::vector<std::optional<std::string>>({"166", "49", "50"}),
        "configurable swatch option IDs must preserve their ordered values");
    assertTrue(
        std::get<std::optional<std::string>>(
            input(inputs, "any.option_id.current_product_manufacturer_attribute_option_id"))
            == std::optional<std::string>("7"),
        "manufacturer option ID must be passed as a scalar override");
    assertTrue(
        std::get<std::vector<std::optional<std::string>>>(
            input(inputs, "any.categories_ids.current_product_categories_ids"))
            == std::vector<std::optional<std::string>>({"12", "15"}),
        "current product categories must preserve their ordering");
    assertTrue(
        std::get<std::vector<std::optional<std::string>>>(
            input(inputs, "any.categories_ids.current_product_category_1_paths"))
            == std::vector<std::optional<std::string>>({"12", "15"}),
        "category paths must be indexed consistently with category IDs");
}

void testEmptySwatchesAreNotMaterializedAsAnOverride()
{
    using namespace m2energetic::detail;
    RuntimeInputMap inputs;
    CurrentProductData product;
    product.entityId = 1;
    applyCurrentProductOverrides(inputs, product);
    assertTrue(
        inputs.find("any.option_ids.current_product_configurable_swatch_option_ids") == inputs.end(),
        "empty configurable swatch values must not add an override");
    assertTrue(
        std::get<std::vector<std::optional<std::string>>>(
            input(inputs, "any.categories_ids.current_product_categories_ids")).empty(),
        "products without categories must carry an empty category list");
}

} // namespace

int main()
{
    try {
        testSystemAndCurrentProductOverrides();
        testEmptySwatchesAreNotMaterializedAsAnOverride();
    } catch (const std::exception &exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }

    std::cout << "M2EnergeticScheduler product context tests passed\n";
    return EXIT_SUCCESS;
}
