#pragma once

#include "snapshot.hpp"
#include "yaml.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace m2energetic {
namespace detail {

std::vector<CompiledConcept> parseConcepts(const YamlNode *value, const std::string &schedulePath);
CompiledQuery compileQuery(const YamlNode *source, const std::string &schedulePath);
void validatePeriods(const YamlNode *periods, const CompiledSchedule &schedule);
CompiledSchedule compileSchedule(const std::filesystem::path &path);
ScheduleSnapshot loadSchedules(const std::string &root);

} // namespace detail
} // namespace m2energetic
