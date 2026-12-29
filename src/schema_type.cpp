#include "schema_type.hpp"

#include <filesystem>
#include <fstream>
#include <regex>
#include <stdexcept>
#include <string>

namespace m2energetic {
namespace detail {
namespace {

bool isMageOS(const std::string &magentoRoot)
{
    if (magentoRoot.empty()) {
        return false;
    }
    const std::filesystem::path path = std::filesystem::path(magentoRoot)
        / "vendor" / "mage-os" / "framework" / "App" / "ProductMetadata.php";
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return false;
    }
    const std::string source(
        (std::istreambuf_iterator<char>(input)),
        std::istreambuf_iterator<char>());
    static const std::regex pattern(
        R"(const\s+DISTRIBUTION_NAME\s*=\s*['"]Mage-OS['"])");
    return std::regex_search(source, pattern);
}

} // namespace

std::string resolveMagentoSchemaType(
    const std::string &magentoRoot,
    const std::string &tablePrefix,
    mysql::MysqlExecutor &executor)
{
    if (isMageOS(magentoRoot)) {
        return "mageos";
    }
    const std::string productTable = tablePrefix + "catalog_product_entity";
    const std::string companyTable = tablePrefix + "company_advanced_customer_entity";
    const mysql::QueryResult result = executor.execute(
        "SELECT EXISTS(SELECT 1 FROM INFORMATION_SCHEMA.COLUMNS "
        "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = ? AND COLUMN_NAME = 'row_id') AS has_row_id, "
        "EXISTS(SELECT 1 FROM INFORMATION_SCHEMA.TABLES "
        "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = ?) AS has_company_table",
        {productTable, companyTable});
    if (result.columns.size() < 2 || result.rows.size() != 1 || result.rows.front().size() < 2) {
        throw std::runtime_error("schema detection query returned an invalid result");
    }
    const auto trueValue = [](const std::optional<std::string> &value) {
        return value.has_value() && (*value == "1" || *value == "true");
    };
    if (!trueValue(result.rows.front()[0])) {
        return "magento";
    }
    return trueValue(result.rows.front()[1]) ? "b2b" : "ee";
}

} // namespace detail
} // namespace m2energetic
