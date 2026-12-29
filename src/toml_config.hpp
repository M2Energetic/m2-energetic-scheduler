#pragma once

#include <filesystem>
#include <string>

#include "snapshot.hpp"

namespace m2energetic {
namespace detail {

void loadTomlSettings(const std::filesystem::path &configPath, ScheduleSnapshot &snapshot);

} // namespace detail
} // namespace m2energetic
