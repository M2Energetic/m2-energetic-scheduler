#pragma once

#include "redis_client.hpp"

#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace m2energetic {
namespace detail {

class RedisPoolRegistry {
public:
    std::shared_ptr<RedisClient> get(const RedisClientOptions &options);

private:
    std::mutex mutex;
    std::map<std::string, std::shared_ptr<RedisClient>> clients;
};

} // namespace detail
} // namespace m2energetic
