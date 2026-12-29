#include "product_context.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

namespace m2energetic {
namespace detail {
namespace {

constexpr long CategoryEntityTypeId = 3;
constexpr long ProductEntityTypeId = 4;

std::string qualifiedTable(const std::string &prefix, const std::string &name)
{
    return "`" + prefix + name + "`";
}

std::optional<std::string> bindValue(long value)
{
    return std::to_string(value);
}

long parseLong(const std::optional<std::string> &value, const std::string &label)
{
    if (!value.has_value()) {
        throw std::runtime_error(label + " is null");
    }
    long result = 0;
    const char *begin = value->data();
    const char *end = begin + value->size();
    const auto parsed = std::from_chars(begin, end, result);
    if (parsed.ec != std::errc() || parsed.ptr != end) {
        throw std::runtime_error(label + " is not an integer");
    }
    return result;
}

std::optional<std::string> valueAt(
    const mysql::QueryResult &result,
    std::size_t row,
    std::size_t column)
{
    if (result.rows.size() <= row || result.rows[row].size() <= column) {
        return std::nullopt;
    }
    return result.rows[row][column];
}

std::vector<std::string> splitCommaSeparated(const std::optional<std::string> &value)
{
    std::vector<std::string> result;
    if (!value.has_value() || value->empty()) {
        return result;
    }

    std::size_t offset = 0;
    while (offset <= value->size()) {
        const std::size_t separator = value->find(',', offset);
        const std::size_t end = separator == std::string::npos ? value->size() : separator;
        if (end > offset) {
            result.push_back(value->substr(offset, end - offset));
        }
        if (separator == std::string::npos) {
            break;
        }
        offset = separator + 1;
    }
    return result;
}

RuntimeInputValue scalarInput(long value)
{
    return std::optional<std::string>(std::to_string(value));
}

RuntimeInputValue stringListInput(const std::vector<std::string> &values)
{
    std::vector<std::optional<std::string>> result;
    result.reserve(values.size());
    for (const std::string &value : values) {
        result.push_back(value);
    }
    return result;
}

RuntimeInputValue longListInput(const std::vector<long> &values)
{
    std::vector<std::optional<std::string>> result;
    result.reserve(values.size());
    for (long value : values) {
        result.push_back(std::to_string(value));
    }
    return result;
}

std::string frontendAttributeValueSubquery(
    const std::string &valueTable,
    const std::string &productEntityTable,
    const std::string &productLinkField)
{
    return "SELECT product_value.attribute_id, "
        "COALESCE(" 
        "MAX(CASE WHEN product_value.store_id = ? THEN product_value.value END), "
        "MAX(CASE WHEN product_value.store_id = 0 THEN product_value.value END)" 
        ") AS value "
        "FROM " + valueTable + " AS product_value "
        "JOIN " + productEntityTable + " AS product_entity "
        "ON product_entity." + productLinkField + " = product_value." + productLinkField + " "
        "WHERE product_entity.entity_id = ? AND product_value.store_id IN (0, ?) "
        "GROUP BY product_value.attribute_id";
}

std::string productLinkField(const std::string &schemaType)
{
    std::string normalized = schemaType;
    std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](unsigned char value) {
        return static_cast<char>(std::tolower(value));
    });
    return (normalized == "ee" || normalized == "b2b") ? "row_id" : "entity_id";
}

std::vector<std::optional<std::string>> productAttributeValueBinds(
    long storeId,
    long productId,
    long attributeSetId)
{
    std::vector<std::optional<std::string>> values;
    values.reserve(11);
    for (int index = 0; index < 3; ++index) {
        values.push_back(bindValue(storeId));
        values.push_back(bindValue(productId));
        values.push_back(bindValue(storeId));
    }
    values.push_back(bindValue(attributeSetId));
    values.push_back(bindValue(ProductEntityTypeId));
    return values;
}

std::vector<std::string> categoryPathAfterRoot(const std::string &path, long rootCategoryId)
{
    const std::string root = std::to_string(rootCategoryId);
    std::vector<std::string> components;
    std::size_t offset = 0;
    while (offset <= path.size()) {
        const std::size_t separator = path.find('/', offset);
        const std::size_t end = separator == std::string::npos ? path.size() : separator;
        components.push_back(path.substr(offset, end - offset));
        if (separator == std::string::npos) {
            break;
        }
        offset = separator + 1;
    }

    const auto rootPosition = std::find(components.begin(), components.end(), root);
    if (rootPosition == components.end()) {
        return {};
    }
    return std::vector<std::string>(rootPosition + 1, components.end());
}

} // namespace

SystemEntitiesData loadSystemEntities(
    const mysql::MysqlExecutor &executor,
    const std::string &tablePrefix,
    long storeId)
{
    static const std::vector<std::string> productAttributeCodes = {
        "sku",
        "status",
        "visibility",
        "manufacturer",
        "media_gallery",
        "price",
        "special_price",
        "special_from_date",
        "special_to_date",
    };
    static const std::vector<std::string> categoryAttributeCodes = {"is_active"};

    const std::string attributeTable = qualifiedTable(tablePrefix, "eav_attribute");
    std::string attributeSql =
        "SELECT entity_type_id, attribute_code, attribute_id FROM " + attributeTable + " "
        "WHERE entity_type_id IN (?, ?) AND attribute_code IN (";
    const std::size_t codeCount = productAttributeCodes.size() + categoryAttributeCodes.size();
    for (std::size_t index = 0; index < codeCount; ++index) {
        if (index != 0) {
            attributeSql += ", ";
        }
        attributeSql += "?";
    }
    attributeSql += ") ORDER BY entity_type_id, attribute_id";

    std::vector<std::optional<std::string>> attributeBinds = {
        bindValue(CategoryEntityTypeId),
        bindValue(ProductEntityTypeId),
    };
    for (const std::string &code : categoryAttributeCodes) {
        attributeBinds.push_back(code);
    }
    for (const std::string &code : productAttributeCodes) {
        attributeBinds.push_back(code);
    }

    const mysql::QueryResult attributeRows = executor.execute(attributeSql, attributeBinds);
    SystemEntitiesData result;
    for (std::size_t row = 0; row < attributeRows.rows.size(); ++row) {
        const long entityTypeId = parseLong(valueAt(attributeRows, row, 0), "attribute entity_type_id");
        const std::optional<std::string> codeValue = valueAt(attributeRows, row, 1);
        if (!codeValue.has_value()) {
            throw std::runtime_error("attribute_code is null");
        }
        const long attributeId = parseLong(valueAt(attributeRows, row, 2), "attribute_id");
        if (entityTypeId == CategoryEntityTypeId) {
            result.attributes.category[*codeValue] = attributeId;
        } else if (entityTypeId == ProductEntityTypeId) {
            result.attributes.product[*codeValue] = attributeId;
            if (*codeValue == "price" || *codeValue == "special_price") {
                result.attributes.priceAndSpecialPriceAttributeIds.push_back(attributeId);
            }
            if (*codeValue == "special_from_date" || *codeValue == "special_to_date") {
                result.attributes.specialFromDateAndSpecialToDateAttributeIds.push_back(attributeId);
            }
        }
    }

    const mysql::QueryResult listingRows = executor.execute(
        "SELECT attribute.backend_type, "
        "GROUP_CONCAT(attribute.attribute_id ORDER BY attribute.attribute_id SEPARATOR ',') "
        "FROM " + attributeTable + " AS attribute "
        "JOIN " + qualifiedTable(tablePrefix, "catalog_eav_attribute") + " AS catalog_attribute "
        "ON catalog_attribute.attribute_id = attribute.attribute_id "
        "WHERE attribute.entity_type_id = ? AND catalog_attribute.used_in_product_listing = 1 "
        "AND attribute.backend_type <> 'static' GROUP BY attribute.backend_type "
        "ORDER BY attribute.backend_type",
        {bindValue(ProductEntityTypeId)});
    for (std::size_t row = 0; row < listingRows.rows.size(); ++row) {
        const std::optional<std::string> backendType = valueAt(listingRows, row, 0);
        if (!backendType.has_value()) {
            throw std::runtime_error("product listing backend_type is null");
        }
        result.attributes.usedInProductListingAttributesIdsPerBackend[*backendType] =
            splitCommaSeparated(valueAt(listingRows, row, 1));
    }
    const auto decimalListing = result.attributes.usedInProductListingAttributesIdsPerBackend.find("decimal");
    if (decimalListing != result.attributes.usedInProductListingAttributesIdsPerBackend.end()) {
        result.attributes.usedInProductListingDecimalAttributesWithoutPriceIds = decimalListing->second;
        const auto priceAttribute = result.attributes.product.find("price");
        if (priceAttribute != result.attributes.product.end()) {
            const std::string priceId = std::to_string(priceAttribute->second);
            auto &withoutPrice = result.attributes.usedInProductListingDecimalAttributesWithoutPriceIds;
            withoutPrice.erase(std::remove(withoutPrice.begin(), withoutPrice.end(), priceId), withoutPrice.end());
        }
    }

    const mysql::QueryResult rootCategoryRows = executor.execute(
        "SELECT store_group.root_category_id FROM " + qualifiedTable(tablePrefix, "store") + " AS store "
        "JOIN " + qualifiedTable(tablePrefix, "store_group") + " AS store_group "
        "ON store_group.group_id = store.group_id WHERE store.store_id = ?",
        {bindValue(storeId)});
    if (!rootCategoryRows.rows.empty()) {
        const std::optional<std::string> rootCategory = valueAt(rootCategoryRows, 0, 0);
        if (rootCategory.has_value()) {
            result.rootCategoryId = parseLong(rootCategory, "root_category_id");
        }
    }
    return result;
}

CurrentProductData loadCurrentProduct(
    const mysql::MysqlExecutor &executor,
    const std::string &tablePrefix,
    const std::string &schemaType,
    long storeId,
    long productId,
    const SystemEntitiesData &systemEntities)
{
    const std::string productLink = productLinkField(schemaType);
    const std::string identifierField = "entity_id";
    const std::string productEntityTable = qualifiedTable(tablePrefix, "catalog_product_entity");
    const std::string attributeTable = qualifiedTable(tablePrefix, "eav_attribute");

    const mysql::QueryResult baseRows = executor.execute(
        "SELECT attribute_set_id, type_id, sku FROM " + productEntityTable + " "
        "WHERE " + identifierField + " = ? LIMIT 1",
        {bindValue(productId)});
    if (baseRows.rows.empty()) {
        return CurrentProductData();
    }
    const long attributeSetId = parseLong(valueAt(baseRows, 0, 0), "current product attribute_set_id");
    const std::optional<std::string> productType = valueAt(baseRows, 0, 1);

    CurrentProductData result;
    result.entityId = productId;
    result.productType = productType.value_or("");
    result.sku = valueAt(baseRows, 0, 2).value_or("");

    const mysql::QueryResult attributeRows = executor.execute(
        "SELECT attribute.backend_type, "
        "GROUP_CONCAT(attribute.attribute_id ORDER BY attribute.attribute_id SEPARATOR ',') "
        "FROM " + qualifiedTable(tablePrefix, "eav_entity_attribute") + " AS entity_attribute "
        "JOIN " + attributeTable + " AS attribute ON attribute.attribute_id = entity_attribute.attribute_id "
        "WHERE entity_attribute.attribute_set_id = ? AND attribute.entity_type_id = ? "
        "AND attribute.backend_type <> 'static' GROUP BY attribute.backend_type ORDER BY attribute.backend_type",
        {bindValue(attributeSetId), bindValue(ProductEntityTypeId)});
    for (std::size_t row = 0; row < attributeRows.rows.size(); ++row) {
        const std::optional<std::string> backendType = valueAt(attributeRows, row, 0);
        if (!backendType.has_value()) {
            throw std::runtime_error("current product attribute backend_type is null");
        }
        result.attributesIdsPerBackend[*backendType] = splitCommaSeparated(valueAt(attributeRows, row, 1));
    }

    const std::string intTable = qualifiedTable(tablePrefix, "catalog_product_entity_int");
    const std::string textTable = qualifiedTable(tablePrefix, "catalog_product_entity_text");
    const std::string varcharTable = qualifiedTable(tablePrefix, "catalog_product_entity_varchar");
    const std::string optionValuesSql =
        "SELECT attribute.attribute_id, values_by_attribute.value "
        "FROM " + qualifiedTable(tablePrefix, "eav_entity_attribute") + " AS entity_attribute "
        "JOIN " + attributeTable + " AS attribute ON attribute.attribute_id = entity_attribute.attribute_id "
        "JOIN " + qualifiedTable(tablePrefix, "catalog_eav_attribute") + " AS catalog_attribute "
        "ON catalog_attribute.attribute_id = attribute.attribute_id "
        "LEFT JOIN (" + frontendAttributeValueSubquery(intTable, productEntityTable, productLink)
        + " UNION ALL " + frontendAttributeValueSubquery(textTable, productEntityTable, productLink)
        + " UNION ALL " + frontendAttributeValueSubquery(varcharTable, productEntityTable, productLink)
        + ") AS values_by_attribute ON values_by_attribute.attribute_id = attribute.attribute_id "
        "WHERE entity_attribute.attribute_set_id = ? AND attribute.entity_type_id = ? "
        "AND catalog_attribute.is_visible_on_front = 1 "
        "AND attribute.frontend_input IN ('select', 'multiselect') ORDER BY attribute.attribute_id";
    const mysql::QueryResult optionValueRows = executor.execute(
        optionValuesSql,
        productAttributeValueBinds(storeId, productId, attributeSetId));
    for (std::size_t row = 0; row < optionValueRows.rows.size(); ++row) {
        const long attributeId = parseLong(valueAt(optionValueRows, row, 0), "frontend attribute_id");
        std::vector<std::string> optionIds = splitCommaSeparated(valueAt(optionValueRows, row, 1));
        if (optionIds.empty()) {
            optionIds.emplace_back();
        }
        result.attributeOptionIds[std::to_string(attributeId)] = std::move(optionIds);
    }

    const mysql::QueryResult swatchRows = executor.execute(
        "SELECT COALESCE(store_value.value, default_value.value) AS option_id "
        "FROM " + qualifiedTable(tablePrefix, "catalog_product_super_attribute") + " AS super_attribute "
        "JOIN " + productEntityTable + " AS parent_product "
        "ON parent_product." + productLink + " = super_attribute.product_id "
        "JOIN " + qualifiedTable(tablePrefix, "catalog_product_super_link") + " AS product_link "
        "ON product_link.parent_id = parent_product." + productLink + " "
        "JOIN " + productEntityTable + " AS child_product "
        "ON child_product." + identifierField + " = product_link.product_id "
        "LEFT JOIN " + intTable + " AS default_value "
        "ON default_value." + productLink + " = child_product." + productLink + " "
        "AND default_value.attribute_id = super_attribute.attribute_id AND default_value.store_id = 0 "
        "LEFT JOIN " + intTable + " AS store_value "
        "ON store_value." + productLink + " = child_product." + productLink + " "
        "AND store_value.attribute_id = super_attribute.attribute_id AND store_value.store_id = ? "
        "WHERE parent_product." + identifierField + " = ? "
        "AND COALESCE(store_value.value, default_value.value) IS NOT NULL "
        "ORDER BY product_link.product_id ASC, super_attribute.position ASC, "
        "super_attribute.product_super_attribute_id ASC",
        {bindValue(storeId), bindValue(productId)});
    std::set<std::string> seenSwatchIds;
    for (std::size_t row = 0; row < swatchRows.rows.size(); ++row) {
        const std::optional<std::string> optionId = valueAt(swatchRows, row, 0);
        if (optionId.has_value() && !optionId->empty() && seenSwatchIds.insert(*optionId).second) {
            result.configurableSwatchOptionIds.push_back(*optionId);
        }
    }

    const auto manufacturerAttribute = systemEntities.attributes.product.find("manufacturer");
    if (manufacturerAttribute == systemEntities.attributes.product.end()) {
        throw std::runtime_error("manufacturer product attribute is missing from system entities");
    }
    const mysql::QueryResult manufacturerRows = executor.execute(
        "SELECT product_value.value FROM " + intTable + " AS product_value "
        "JOIN " + productEntityTable + " AS product_entity "
        "ON product_entity." + productLink + " = product_value." + productLink + " "
        "WHERE product_value.store_id = ? AND product_value.attribute_id = ? "
        "AND product_entity." + identifierField + " = ? LIMIT 1",
        {
            bindValue(0),
            bindValue(manufacturerAttribute->second),
            bindValue(productId),
        });
    if (!manufacturerRows.rows.empty()) {
        const std::optional<std::string> manufacturerOption = valueAt(manufacturerRows, 0, 0);
        if (manufacturerOption.has_value()) {
            result.manufacturerAttributeOptionId = parseLong(manufacturerOption, "manufacturer option_id");
        }
    }

    const mysql::QueryResult categoryIdRows = executor.execute(
        "SELECT GROUP_CONCAT(category_id SEPARATOR ',') FROM "
            + qualifiedTable(tablePrefix, "catalog_category_product") + " WHERE product_id = ?",
        {bindValue(productId)});
    const std::vector<std::string> rawCategoryIds = splitCommaSeparated(valueAt(categoryIdRows, 0, 0));
    if (!rawCategoryIds.empty()) {
        std::string categorySql = "SELECT entity_id, path FROM "
            + qualifiedTable(tablePrefix, "catalog_category_entity") + " WHERE entity_id IN (";
        std::vector<std::optional<std::string>> categoryBinds;
        categoryBinds.reserve(rawCategoryIds.size());
        for (std::size_t index = 0; index < rawCategoryIds.size(); ++index) {
            if (index != 0) {
                categorySql += ", ";
            }
            categorySql += "?";
            categoryBinds.push_back(rawCategoryIds[index]);
        }
        categorySql += ") ORDER BY entity_id";
        const mysql::QueryResult categoryRows = executor.execute(categorySql, categoryBinds);
        for (std::size_t row = 0; row < categoryRows.rows.size(); ++row) {
            const long categoryId = parseLong(valueAt(categoryRows, row, 0), "category entity_id");
            const std::optional<std::string> path = valueAt(categoryRows, row, 1);
            if (!path.has_value()) {
                throw std::runtime_error("category path is null");
            }
            result.categoriesIds.push_back(categoryId);
            result.categoriesPaths[categoryId] = categoryPathAfterRoot(*path, systemEntities.rootCategoryId);
        }
    }
    return result;
}

void applySystemEntityOverrides(RuntimeInputMap &inputs, const SystemEntitiesData &data)
{
    inputs["any.category_id.default_root"] = scalarInput(data.rootCategoryId);
}

void applyCurrentProductOverrides(RuntimeInputMap &inputs, const CurrentProductData &data)
{
    inputs["any.entity_id.current_product"] = scalarInput(data.entityId);
    for (const auto &entry : data.attributesIdsPerBackend) {
        inputs["any.attributes_ids.current_product_" + entry.first + "_attributes_ids"] =
            stringListInput(entry.second);
    }
    if (!data.configurableSwatchOptionIds.empty()) {
        inputs["any.option_ids.current_product_configurable_swatch_option_ids"] =
            stringListInput(data.configurableSwatchOptionIds);
    }
    inputs["any.option_id.current_product_manufacturer_attribute_option_id"] =
        scalarInput(data.manufacturerAttributeOptionId);
    inputs["any.categories_ids.current_product_categories_ids"] = longListInput(data.categoriesIds);
    for (std::size_t index = 0; index < data.categoriesIds.size(); ++index) {
        const long categoryId = data.categoriesIds[index];
        const auto paths = data.categoriesPaths.find(categoryId);
        if (paths != data.categoriesPaths.end()) {
            inputs["any.categories_ids.current_product_category_" + std::to_string(index) + "_paths"] =
                stringListInput(paths->second);
        }
    }
}

} // namespace detail
} // namespace m2energetic
