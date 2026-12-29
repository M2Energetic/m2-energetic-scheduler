#include "redis_pool.hpp"

#include <stdexcept>

namespace m2energetic {
namespace detail {

std::shared_ptr<RedisClient> RedisPoolRegistry::get(const RedisClientOptions &options)
{
    const std::string key = options.network + "|" + options.address + "|"
        + std::to_string(options.port) + "|" + options.password + "|"
        + std::to_string(options.database);
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = clients.find(key);
    if (found != clients.end()) {
        return found->second;
    }
    auto client = std::make_shared<RedisClient>(options);
    client->connect();
    clients.emplace(key, client);
    return client;
}

} // namespace detail
} // namespace m2energetic
