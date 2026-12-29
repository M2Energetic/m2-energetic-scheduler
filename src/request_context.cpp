#include "request_context.hpp"

#include "mysql_executor.hpp"
#include "schema_type.hpp"
#include "php_session_reader.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <regex>
#include <stdexcept>
#include <string>
#include <vector>

namespace m2energetic {
namespace detail {
namespace {

using mysql::MysqlExecutor;
using mysql::QueryResult;

std::string qualifiedTable(const std::string &prefix, const std::string &name)
{
    return "`" + prefix + name + "`";
}

std::optional<std::string> firstValue(const QueryResult &result, std::size_t column)
{
    if (result.rows.empty() || result.rows.front().size() <= column) {
        return std::nullopt;
    }
    return result.rows.front()[column];
}


long longValue(const std::optional<std::string> &value, const std::string &label)
{
    if (!value.has_value()) {
        throw std::runtime_error(label + " is null");
    }
    long result = 0;
    const auto parsed = std::from_chars(value->data(), value->data() + value->size(), result);
    if (parsed.ec != std::errc() || parsed.ptr != value->data() + value->size()) {
        throw std::runtime_error(label + " is not an integer");
    }
    return result;
}

RuntimeInputValue scalarInput(const std::string &value)
{
    return std::optional<std::string>(value);
}

std::string resolveSchemaType(
    const MysqlExecutor &executor,
    const TriggerPayload &payload,
    const std::string &magentoRoot)
{
    return resolveMagentoSchemaType(
        magentoRoot,
        payload.tablePrefix,
        const_cast<MysqlExecutor &>(executor));
}

long resolveActiveThemeId(
    const MysqlExecutor &executor,
    const TriggerPayload &payload)
{
    if (payload.storeId <= 0) {
        throw std::runtime_error("store_id must be greater than 0 to resolve the active theme");
    }

    const QueryResult result = executor.execute(
        "SELECT value FROM " + qualifiedTable(payload.tablePrefix, "core_config_data")
            + " WHERE path = ? AND ((scope = 'stores' AND scope_id = ?)"
            " OR (scope = 'websites' AND scope_id = ?)"
            " OR (scope = 'default' AND scope_id = 0))"
            " ORDER BY CASE scope WHEN 'stores' THEN 0 WHEN 'websites' THEN 1 ELSE 2 END"
            " LIMIT 1",
        {
            std::string("design/theme/theme_id"),
            std::to_string(payload.storeId),
            std::to_string(payload.websiteId),
        });
    const std::optional<std::string> value = firstValue(result, 0);
    const long themeId = longValue(value, "active theme_id");
    if (themeId <= 0) {
        throw std::runtime_error("active theme_id must be greater than 0");
    }
    return themeId;
}

bool resolveHyvaTheme(
    const MysqlExecutor &executor,
    const TriggerPayload &payload)
{
    long themeId = resolveActiveThemeId(executor, payload);
    std::vector<long> seen;
    for (std::size_t depth = 0; depth < 32; ++depth) {
        if (std::find(seen.begin(), seen.end(), themeId) != seen.end()) {
            throw std::runtime_error("theme parent cycle detected");
        }
        seen.push_back(themeId);

        const QueryResult result = executor.execute(
            "SELECT theme_id, parent_id, theme_path FROM "
                + qualifiedTable(payload.tablePrefix, "theme") + " WHERE theme_id = ? LIMIT 1",
            {std::to_string(themeId)});
        if (result.rows.empty() || result.rows.front().size() < 3) {
            throw std::runtime_error("active theme record does not exist");
        }

        const std::optional<std::string> pathValue = result.rows.front()[2];
        if (!pathValue.has_value()) {
            throw std::runtime_error("active theme path is null");
        }
        std::string normalized = *pathValue;
        std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](unsigned char value) {
            return static_cast<char>(std::tolower(value));
        });
        if (normalized.compare(0, 5, "hyva/") == 0) {
            return true;
        }

        const std::optional<std::string> parentId = result.rows.front()[1];
        if (!parentId.has_value()) {
            return false;
        }
        themeId = longValue(parentId, "theme parent_id");
    }
    throw std::runtime_error("theme parent chain exceeds maximum depth");
}

void addCustomerOverrides(RuntimeInputMap &inputs, const CurrentCustomerContext &customer)
{
    inputs["any.current_customer_id"] = scalarInput(
        customer.customerId.has_value() ? std::to_string(*customer.customerId) : "0");
    inputs["any.current_customer_group_id"] = scalarInput(std::to_string(customer.customerGroupId));
    inputs["any.current_customer_email"] = scalarInput(customer.email);
}

} // namespace

PreparedScheduleRequest prepareScheduleRequest(
    const CompiledBlueprint &blueprint,
    const TriggerPayload &payload,
    const std::string &magentoRoot,
    std::chrono::seconds queryTimeout,
    mysql::MysqlExecutorPool &connectionPool,
    const std::function<void(const std::string &)> &onScheduleSelected,
    const std::function<void(double)> &onConceptsMaterialized)
{
    static_cast<void>(queryTimeout);
    std::shared_ptr<mysql::MysqlExecutor> pooled = connectionPool.acquire();
    bool released = false;
    const auto releasePooled = [&]() {
        if (!released) {
            released = true;
            connectionPool.release(std::move(pooled));
        }
    };
    struct ReleaseGuard {
        const std::function<void()> &release;
        ~ReleaseGuard() { release(); }
    } guard{releasePooled};
    MysqlExecutor &executor = *pooled;

    PreparedScheduleRequest prepared;
    prepared.inputs = payload.contextOverrides;
    prepared.schemaType = resolveSchemaType(executor, payload, magentoRoot);
    prepared.isHyva = resolveHyvaTheme(executor, payload);
    const CurrentCustomerContext customer = resolveCurrentCustomer(
        payload,
        executor);
    prepared.isGuest = customer.isGuest;
    addCustomerOverrides(prepared.inputs, customer);
    prepared.systemEntities = loadSystemEntities(executor, payload.tablePrefix, payload.storeId);
    if (payload.currentProductId.has_value()) {
        prepared.currentProduct = loadCurrentProduct(
            executor,
            payload.tablePrefix,
            prepared.schemaType,
            payload.storeId,
            *payload.currentProductId,
            prepared.systemEntities);
    }
    prepared.productType = prepared.currentProduct.productType;
    applySystemEntityOverrides(prepared.inputs, prepared.systemEntities);
    if (payload.currentProductId.has_value()) {
        applyCurrentProductOverrides(prepared.inputs, prepared.currentProduct);
    }

    ScheduleRequest request;
    request.scheduleName = payload.scheduleName.empty()
        ? resolveScheduleName(payload.scheduleType, prepared.schemaType, prepared.isHyva)
        : payload.scheduleName;
    request.variation = payload.variation;
    request.fullActionName = payload.fullActionName;
    request.productType = prepared.productType;
    request.isGuest = prepared.isGuest;
    request.isColdRequest = payload.isColdRequest;
    request.isHyva = prepared.isHyva;
    prepared.schedule = &selectSchedule(blueprint.schedules, request);
    if (onScheduleSelected) {
        onScheduleSelected(prepared.schedule->path);
    }

    // Return the prepare-phase connection to the pool before materializing
    // concepts, so the pool is not held while concept workers borrow their own.
    releasePooled();

    const auto materializeStart = std::chrono::steady_clock::now();
    const RuntimeInputMap conceptInputs = materializeConceptInputs(
        *prepared.schedule,
        prepared.inputs,
        connectionPool,
        payload.tablePrefix,
        blueprint.pipelineConcurrency);
    prepared.materializedConceptCount = conceptInputs.size();
    prepared.conceptMaterializationSeconds = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - materializeStart).count();
    if (onConceptsMaterialized) {
        onConceptsMaterialized(prepared.conceptMaterializationSeconds);
    }

    // The blueprint itself is precompiled per schedule; the per-request work is
    // merging the materialized inputs into the global input map.
    const auto blueprintStart = std::chrono::steady_clock::now();
    for (const auto &input : conceptInputs) {
        prepared.inputs[input.first] = input.second;
    }
    prepared.blueprintBuildSeconds = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - blueprintStart).count();
    return prepared;
}

} // namespace detail
} // namespace m2energetic
