#pragma once

#include "concept_materializer.hpp"
#include "mysql_executor.hpp"

#include <map>
#include <string>
#include <vector>

namespace m2energetic {
namespace detail {

struct SystemEntitiesAttributes {
    std::map<std::string, long> product;
    std::map<std::string, long> category;
    std::map<std::string, std::vector<std::string>> usedInProductListingAttributesIdsPerBackend;
    std::vector<std::string> usedInProductListingDecimalAttributesWithoutPriceIds;
    std::vector<long> priceAndSpecialPriceAttributeIds;
    std::vector<long> specialFromDateAndSpecialToDateAttributeIds;
};

struct SystemEntitiesData {
    SystemEntitiesAttributes attributes;
    long rootCategoryId = 0;
};

struct CurrentProductData {
    long entityId = 0;
    std::string productType;
    std::string sku;
    std::map<std::string, std::vector<std::string>> attributesIdsPerBackend;
    std::map<std::string, std::vector<std::string>> attributeOptionIds;
    std::vector<std::string> configurableSwatchOptionIds;
    long manufacturerAttributeOptionId = 0;
    std::vector<long> categoriesIds;
    std::map<long, std::vector<std::string>> categoriesPaths;
};

SystemEntitiesData loadSystemEntities(
    const mysql::MysqlExecutor &executor,
    const std::string &tablePrefix,
    long storeId);

CurrentProductData loadCurrentProduct(
    const mysql::MysqlExecutor &executor,
    const std::string &tablePrefix,
    const std::string &schemaType,
    long storeId,
    long productId,
    const SystemEntitiesData &systemEntities);

void applySystemEntityOverrides(RuntimeInputMap &inputs, const SystemEntitiesData &data);
void applyCurrentProductOverrides(RuntimeInputMap &inputs, const CurrentProductData &data);

} // namespace detail
} // namespace m2energetic
