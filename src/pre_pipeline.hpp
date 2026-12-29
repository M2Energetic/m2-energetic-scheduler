#pragma once

#include "product_context.hpp"
#include "query_graph.hpp"
#include "snapshot.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace m2energetic {
namespace detail {

struct PrePipelineOutput {
    CompiledQuery query;
    std::string partitionColumn;
    std::string partitionValue;
};

struct PrePipelineAuxiliary {
    CompiledQuery producer;
    std::vector<PrePipelineOutput> outputs;
};

struct PrePipelinePlan {
    std::vector<PrePipelineAuxiliary> queries;

    std::size_t materializedQueryCount() const;
};

PrePipelinePlan buildPrePipelinePlan(
    const CompiledSchedule &schedule,
    const CurrentProductData &currentProduct,
    const std::string &tablePrefix,
    long storeId);

std::size_t enqueuePrePipeline(
    PrePipelinePlan &plan,
    QueryGraphExecution &execution);

QueryGraphResult summarizePrePipeline(const QueryGraphResult &combined);

} // namespace detail
} // namespace m2energetic
