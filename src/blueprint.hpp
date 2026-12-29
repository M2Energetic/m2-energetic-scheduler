#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "snapshot.hpp"

namespace m2energetic {
namespace detail {

struct CompiledBlueprint {
    int pipelineConcurrency = 4;
    int maxMaterializedQueries = 10000;
    std::vector<CompiledSchedule> schedules;
    std::size_t queryCount = 0;
};

CompiledBlueprint buildBlueprint(ScheduleSnapshot snapshot);

} // namespace detail
} // namespace m2energetic
