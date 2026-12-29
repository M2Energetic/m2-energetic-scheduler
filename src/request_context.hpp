#pragma once

#include "blueprint.hpp"
#include "concept_materializer.hpp"
#include "mysql_executor_pool.hpp"
#include "product_context.hpp"
#include "query_graph.hpp"
#include "schedule_selector.hpp"
#include "trigger_payload.hpp"

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace m2energetic {
namespace detail {

struct PreparedScheduleRequest {
    const CompiledSchedule *schedule = nullptr;
    std::string schemaType;
    std::string productType;
    SystemEntitiesData systemEntities;
    CurrentProductData currentProduct;
    bool isGuest = true;
    bool isHyva = false;
    RuntimeInputMap inputs;
    QueryGraphResult queryGraphResult;
    std::size_t prePipelineExecutedQueryCount = 0;
    std::size_t prePipelineFailedQueryCount = 0;
    std::size_t prePipelineCachedResultCount = 0;
    std::string prePipelineCacheIdSample;
    std::string prePipelineSqlSample;
    std::vector<std::string> prePipelineFailureMessages;
    std::size_t materializedConceptCount = 0;
    double blueprintBuildSeconds = 0.0;
    double conceptMaterializationSeconds = 0.0;
    std::unique_ptr<QueryGraphExecution> queryGraphExecution;
};

PreparedScheduleRequest prepareScheduleRequest(
    const CompiledBlueprint &blueprint,
    const TriggerPayload &payload,
    const std::string &magentoRoot,
    std::chrono::seconds queryTimeout,
    mysql::MysqlExecutorPool &connectionPool,
    const std::function<void(const std::string &)> &onScheduleSelected = {},
    const std::function<void(double)> &onConceptsMaterialized = {});

} // namespace detail
} // namespace m2energetic
