#include "toml_config.hpp"

#include "config.hpp"

namespace m2energetic {
namespace detail {

void loadTomlSettings(const std::filesystem::path &configPath, ScheduleSnapshot &snapshot)
{
    const std::filesystem::path schedulerDir = configPath.parent_path();
    const std::filesystem::path root = schedulerDir.parent_path().parent_path().parent_path();
    SchedulerOptions options;
    loadSchedulerOptionsFile(root.string(), options);
    snapshot.pipelineConcurrency = options.pipelineConcurrency;
    snapshot.maxMaterializedQueries = options.maxMaterializedQueries;
}

} // namespace detail
} // namespace m2energetic
