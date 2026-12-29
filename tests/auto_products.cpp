#include "auto_products.hpp"
#include "hash.hpp"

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

void testSeedScoreMatchesGo()
{
    assertTrue(autoProductSeedScore(std::nullopt, 123) == 0, "no seed");
    assertTrue(autoProductSeedScore(123, 456) == 71860916481039307LL, "go seed vector");
    assertTrue(autoProductSeedScore(123, 457) == 6036987706918828LL, "go seed vector 2");
    assertTrue(autoProductSeedScore(7, 10) == 58813941013344031LL, "go seed vector 3");
}

void testRequestParsing()
{
    YamlNode values = parseYaml(R"(
mysql_connection: "u:p@tcp(127.0.0.1:3306)/magento"
table_prefix: "mage_"
store_id: "2"
product_type: " simple "
limit: 3
seed: 7
exclude_product_ids: [10, "20", 10]
exclude_link_product_ids: [30, "40", 30]
max_link_loss: 2
)");
    const AutoProductsRequest request = parseAutoProductsRequest(values);
    assertTrue(request.tablePrefix == "mage_", "table prefix");
    assertTrue(request.storeId == 2, "store id");
    assertTrue(request.productType == "simple", "product type trim");
    assertTrue(request.limit == 3, "limit");
    assertTrue(request.seed.has_value() && *request.seed == 7, "seed");
    assertTrue(request.excludeProductIds.size() == 2, "exclude dedupe");
    assertTrue(request.maxLinkLoss.has_value() && *request.maxLinkLoss == 2, "max link loss");
}

void testResponseEncoding()
{
    AutoProductsResponse response;
    response.productIds = {11, 22};
    assertTrue(
        encodeAutoProductsResponse(response) == "{\"message_type\":\"auto_products_provider\",\"product_ids\":[11,22]}",
        "response JSON");
}

} // namespace

int main()
{
    try {
        testSeedScoreMatchesGo();
        testRequestParsing();
        testResponseEncoding();
    } catch (const std::exception &exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "M2EnergeticScheduler auto products tests passed\n";
    return EXIT_SUCCESS;
}
