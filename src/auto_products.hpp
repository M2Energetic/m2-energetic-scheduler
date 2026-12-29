#pragma once

#include "mysql_executor.hpp"
#include "yaml.hpp"

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace m2energetic {
namespace detail {

struct AutoProductsRequest {
    std::string mysqlConnection;
    std::string tablePrefix;
    long long storeId = 0;
    std::string productType;
    int limit = 1;
    std::optional<long long> seed;
    std::vector<long long> excludeProductIds;
    std::vector<long long> excludeLinkProductIds;
    std::optional<int> maxLinkLoss;
};

struct AutoProductsResponse {
    std::string messageType = "auto_products_provider";
    std::vector<long long> productIds;
    std::string error;
};

AutoProductsRequest parseAutoProductsRequest(const YamlNode &values);
std::string resolveSchemaType(const std::string &tablePrefix, mysql::MysqlExecutor &executor);
std::vector<long long> provideAutoProducts(
    const AutoProductsRequest &request,
    const std::string &schemaType,
    mysql::MysqlExecutor &executor);
long long autoProductSeedScore(std::optional<long long> seed, long long productId);
AutoProductsResponse handleAutoProductsRequest(
    const YamlNode &values,
    const std::string &magentoRoot,
    std::chrono::seconds timeout,
    const std::string &remoteAddress = "");
std::string encodeAutoProductsResponse(const AutoProductsResponse &response);

} // namespace detail
} // namespace m2energetic
