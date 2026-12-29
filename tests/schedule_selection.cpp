#include "schedule_selector.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void assertTrue(bool value, const std::string &message)
{
    if (!value) {
        throw std::runtime_error(message);
    }
}

m2energetic::detail::CompiledSchedule makeSchedule(
    const std::string &path,
    const std::string &scheduleName,
    const std::string &variation)
{
    m2energetic::detail::CompiledSchedule schedule;
    schedule.path = path;
    schedule.scheduleName = scheduleName;
    schedule.variation = variation;
    schedule.fullActionName = "catalog_product_view";
    schedule.productType = "simple";
    schedule.isGuest = true;
    schedule.isColdRequest = true;
    schedule.isHyva = false;
    return schedule;
}

void testDefaultScheduleName()
{
    assertTrue(
        m2energetic::detail::resolveScheduleName("default", "magento", false) == "default_luma/magento",
        "default Magento schedule must use the Luma schedule directory");
    assertTrue(
        m2energetic::detail::resolveScheduleName("default", "mageos", true) == "default_hyva/mageos",
        "default MageOS Hyva schedule must use the Hyva schedule directory");
    assertTrue(
        m2energetic::detail::resolveScheduleName("output_rzonca", "ee", true) == "output_rzonca",
        "custom schedule name must not depend on schema or theme");

    m2energetic::detail::CompiledSchedule schedule;
    m2energetic::detail::assignScheduleIdentity(
        schedule,
        "/app/var/energetic/schedules/default_luma/magento/catalog_product_view/cold/simple/guest.yaml",
        "/app/var/energetic/schedules",
        "/app/var/energetic/schedules_variations");

    assertTrue(schedule.scheduleName == "default_luma/magento", "default schedule name must include schema type");
    assertTrue(schedule.variation.empty(), "base schedule must have an empty variation name");
}

void testVariationIdentity()
{
    m2energetic::detail::CompiledSchedule schedule;
    m2energetic::detail::assignScheduleIdentity(
        schedule,
        "/app/var/energetic/schedules_variations/autumn/output_rzonca/catalog_product_view/cold/simple/guest.yaml",
        "/app/var/energetic/schedules",
        "/app/var/energetic/schedules_variations");

    assertTrue(schedule.scheduleName == "output_rzonca", "variation schedule name must use its schedule directory");
    assertTrue(schedule.variation == "autumn", "variation name must be separated from schedule name");
}

void testExactScheduleSelection()
{
    using namespace m2energetic::detail;
    ScheduleSnapshot snapshot;
    snapshot.schedules.push_back(makeSchedule("base.yaml", "default_luma/magento", ""));
    snapshot.schedules.push_back(makeSchedule("variation.yaml", "default_luma/magento", "autumn"));

    ScheduleRequest request;
    request.scheduleName = "default_luma/magento";
    request.fullActionName = "catalog_product_view";
    request.productType = "simple";
    request.isGuest = true;
    request.isColdRequest = true;
    request.isHyva = false;

    const CompiledSchedule &base = selectSchedule(snapshot, request);
    assertTrue(base.path == "base.yaml", "empty variation must select the base schedule");

    request.variation = "autumn";
    const CompiledSchedule &variation = selectSchedule(snapshot, request);
    assertTrue(variation.path == "variation.yaml", "named variation must select its schedule");
}

void testMissingAndAmbiguousSelectionsFail()
{
    using namespace m2energetic::detail;
    ScheduleSnapshot snapshot;
    snapshot.schedules.push_back(makeSchedule("one.yaml", "default_luma/magento", ""));

    ScheduleRequest request;
    request.scheduleName = "default_luma/magento";
    request.fullActionName = "catalog_product_view";
    request.productType = "bundle";
    request.isGuest = true;
    request.isColdRequest = true;
    request.isHyva = false;

    bool missingRejected = false;
    try {
        selectSchedule(snapshot, request);
    } catch (const std::runtime_error &) {
        missingRejected = true;
    }
    assertTrue(missingRejected, "missing schedule must be rejected");

    request.productType = "simple";
    snapshot.schedules.push_back(makeSchedule("duplicate.yaml", "default_luma/magento", ""));
    bool duplicateRejected = false;
    try {
        selectSchedule(snapshot, request);
    } catch (const std::runtime_error &) {
        duplicateRejected = true;
    }
    assertTrue(duplicateRejected, "ambiguous schedule must be rejected");
}

} // namespace

int main()
{
    try {
        testDefaultScheduleName();
        testVariationIdentity();
        testExactScheduleSelection();
        testMissingAndAmbiguousSelectionsFail();
    } catch (const std::exception &exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }

    std::cout << "M2EnergeticScheduler schedule selection tests passed\n";
    return EXIT_SUCCESS;
}
