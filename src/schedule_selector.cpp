#include "schedule_selector.hpp"

#include <filesystem>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;

namespace m2energetic {
namespace detail {
namespace {

fs::path pathWithin(const fs::path &path, const fs::path &root)
{
    const fs::path relative = path.lexically_normal().lexically_relative(root.lexically_normal());
    if (relative.empty() || relative == "." || *relative.begin() == "..") {
        return {};
    }
    return relative;
}

std::vector<std::string> directoryParts(const fs::path &relativePath)
{
    std::vector<std::string> parts;
    for (auto iterator = relativePath.begin(); iterator != relativePath.end(); ++iterator) {
        auto next = iterator;
        ++next;
        if (next == relativePath.end()) {
            break;
        }
        parts.push_back(iterator->string());
    }
    return parts;
}

std::string scheduleNameFromRelativePath(const fs::path &relativePath)
{
    const std::vector<std::string> parts = directoryParts(relativePath);
    if (parts.empty()) {
        return relativePath.stem().string();
    }
    if (parts[0].compare(0, 8, "default_") == 0) {
        if (parts.size() < 2 || parts[1].empty()) {
            throw std::runtime_error("default schedule path must contain a schema type");
        }
        return parts[0] + "/" + parts[1];
    }
    return parts[0];
}

bool matches(const CompiledSchedule &schedule, const ScheduleRequest &request)
{
    return schedule.scheduleName == request.scheduleName
        && schedule.variation == request.variation
        && schedule.fullActionName == request.fullActionName
        && schedule.productType == request.productType
        && schedule.isGuest == request.isGuest
        && schedule.isColdRequest == request.isColdRequest
        && schedule.isHyva == request.isHyva;
}

} // namespace

void assignScheduleIdentity(
    CompiledSchedule &schedule,
    const std::string &path,
    const std::string &schedulesRoot,
    const std::string &variationsRoot)
{
    const fs::path schedulePath(path);
    const fs::path variationRelative = pathWithin(schedulePath, fs::path(variationsRoot));
    if (!variationRelative.empty()) {
        auto iterator = variationRelative.begin();
        schedule.variation = iterator->string();
        ++iterator;
        if (iterator == variationRelative.end()) {
            throw std::runtime_error("variation schedule path must include a schedule path");
        }
        fs::path scheduleRelative;
        for (; iterator != variationRelative.end(); ++iterator) {
            scheduleRelative /= *iterator;
        }
        schedule.scheduleName = scheduleNameFromRelativePath(scheduleRelative);
        return;
    }

    const fs::path scheduleRelative = pathWithin(schedulePath, fs::path(schedulesRoot));
    if (scheduleRelative.empty()) {
        throw std::runtime_error("schedule path is outside configured schedule roots");
    }
    schedule.scheduleName = scheduleNameFromRelativePath(scheduleRelative);
}

std::string resolveScheduleName(
    const std::string &scheduleType,
    const std::string &schemaType,
    bool isHyva)
{
    if (scheduleType != "default") {
        return scheduleType;
    }
    if (schemaType.empty()) {
        throw std::runtime_error("schema type is required for the default schedule");
    }

    return std::string(isHyva ? "default_hyva/" : "default_luma/") + schemaType;
}

const CompiledSchedule &selectSchedule(
    const ScheduleSnapshot &snapshot,
    const ScheduleRequest &request)
{
    return selectSchedule(snapshot.schedules, request);
}

const CompiledSchedule &selectSchedule(
    const std::vector<CompiledSchedule> &schedules,
    const ScheduleRequest &request)
{
    const CompiledSchedule *selected = nullptr;
    for (const CompiledSchedule &schedule : schedules) {
        if (!matches(schedule, request)) {
            continue;
        }
        if (selected != nullptr) {
            throw std::runtime_error("multiple schedules match the requested schedule key");
        }
        selected = &schedule;
    }

    if (selected == nullptr) {
        throw std::runtime_error("no schedule matches the requested schedule key");
    }

    return *selected;
}

} // namespace detail
} // namespace m2energetic
