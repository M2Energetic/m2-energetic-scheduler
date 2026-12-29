#include "trigger_context.hpp"

#include <string>
#include <vector>

namespace m2energetic {
namespace detail {
namespace {

std::optional<std::string> scalar(long value)
{
    return std::to_string(value);
}

RuntimeInputValue stringList(std::vector<long> values)
{
    std::vector<std::optional<std::string>> result;
    result.reserve(values.size());
    for (long value : values) {
        result.push_back(scalar(value));
    }
    return result;
}

} // namespace

void applyWebsiteStoreOverrides(TriggerPayload &payload)
{
    payload.contextOverrides["any.current_website_id"] = scalar(payload.websiteId);
    payload.contextOverrides["any.current_website_code"] = payload.websiteCode;
    payload.contextOverrides["any.current_store_id"] = scalar(payload.storeId);
    payload.contextOverrides["store.store_ids.0_and_current"] = stringList({0, payload.storeId});
    payload.contextOverrides["store.store_ids.current_and_0"] = stringList({payload.storeId, 0});
    payload.contextOverrides["any.current_store_code"] = payload.storeCode;
}

} // namespace detail
} // namespace m2energetic
