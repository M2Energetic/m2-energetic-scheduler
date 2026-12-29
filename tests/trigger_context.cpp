#include "trigger_context.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void assertTrue(bool value, const std::string &message)
{
    if (!value) {
        throw std::runtime_error(message);
    }
}

void testWebsiteAndStoreOverridesTakePrecedence()
{
    using namespace m2energetic::detail;
    TriggerPayload payload;
    payload.websiteId = 3;
    payload.websiteCode = "main";
    payload.storeId = 7;
    payload.storeCode = "default";
    payload.contextOverrides.emplace("any.current_website_id", std::optional<std::string>("91"));
    payload.contextOverrides.emplace("any.current_store_id", std::optional<std::string>("92"));
    payload.contextOverrides.emplace(
        "any.currency.available_currency_codes",
        std::vector<std::optional<std::string>>{
            std::optional<std::string>("USD"),
            std::optional<std::string>("EUR")});

    applyWebsiteStoreOverrides(payload);

    assertTrue(
        payload.contextOverrides.at("any.current_website_id")
            == RuntimeInputValue(std::optional<std::string>("3")),
        "current website ID must come from the trigger metadata");
    assertTrue(
        payload.contextOverrides.at("any.current_website_code")
            == RuntimeInputValue(std::optional<std::string>("main")),
        "current website code must come from the trigger metadata");
    assertTrue(
        payload.contextOverrides.at("any.current_store_id")
            == RuntimeInputValue(std::optional<std::string>("7")),
        "current store ID must come from the trigger metadata");
    assertTrue(
        payload.contextOverrides.at("store.store_ids.0_and_current")
            == RuntimeInputValue(std::vector<std::optional<std::string>>{
                std::optional<std::string>("0"),
                std::optional<std::string>("7")}),
        "store IDs must preserve the zero-then-current ordering");
    assertTrue(
        payload.contextOverrides.at("store.store_ids.current_and_0")
            == RuntimeInputValue(std::vector<std::optional<std::string>>{
                std::optional<std::string>("7"),
                std::optional<std::string>("0")}),
        "store IDs must preserve the current-then-zero ordering");
    assertTrue(
        payload.contextOverrides.at("any.currency.available_currency_codes")
            == RuntimeInputValue(std::vector<std::optional<std::string>>{
                std::optional<std::string>("USD"),
                std::optional<std::string>("EUR")}),
        "non-identity payload overrides must remain intact");
}

} // namespace

int main()
{
    try {
        testWebsiteAndStoreOverridesTakePrecedence();
    } catch (const std::exception &exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }

    std::cout << "M2EnergeticScheduler trigger context tests passed\n";
    return EXIT_SUCCESS;
}
