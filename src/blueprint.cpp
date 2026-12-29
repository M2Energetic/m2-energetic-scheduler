#include "blueprint.hpp"

#include <utility>

namespace m2energetic {
namespace detail {

CompiledBlueprint buildBlueprint(ScheduleSnapshot snapshot)
{
    CompiledBlueprint blueprint;
    blueprint.pipelineConcurrency = snapshot.pipelineConcurrency;
    blueprint.maxMaterializedQueries = snapshot.maxMaterializedQueries;
    blueprint.schedules = std::move(snapshot.schedules);
    blueprint.queryCount = snapshot.queryCount;
    return blueprint;
}

} // namespace detail
} // namespace m2energetic
