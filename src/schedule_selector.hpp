#pragma once

#include "snapshot.hpp"

#include <string>
#include <vector>

namespace m2energetic {
namespace detail {

struct ScheduleRequest {
    std::string scheduleName;
    std::string variation;
    std::string fullActionName;
    std::string productType;
    bool isGuest = false;
    bool isColdRequest = false;
    bool isHyva = false;
};

void assignScheduleIdentity(
    CompiledSchedule &schedule,
    const std::string &path,
    const std::string &schedulesRoot,
    const std::string &variationsRoot);

std::string resolveScheduleName(
    const std::string &scheduleType,
    const std::string &schemaType,
    bool isHyva);

const CompiledSchedule &selectSchedule(
    const ScheduleSnapshot &snapshot,
    const ScheduleRequest &request);
const CompiledSchedule &selectSchedule(
    const std::vector<CompiledSchedule> &schedules,
    const ScheduleRequest &request);

} // namespace detail
} // namespace m2energetic
