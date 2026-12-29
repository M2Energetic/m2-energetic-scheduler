#include "mysql_pool.hpp"

#include <stdexcept>

namespace m2energetic {
namespace detail {

MySQLPoolRegistry::MySQLPoolRegistry(
    int valueMaxOpenConns,
    int valueMaxIdleConns,
    std::chrono::milliseconds valueConnMaxIdleTime)
    : maxOpenConns(valueMaxOpenConns)
    , maxIdleConns(valueMaxIdleConns)
    , connMaxIdleTime(valueConnMaxIdleTime)
{
}

std::shared_ptr<mysql::MysqlExecutorPool> MySQLPoolRegistry::get(
    const std::string &connectionString,
    std::chrono::seconds timeout)
{
    std::lock_guard<std::mutex> lock(mutex);
    const std::string key = connectionString + "|" + std::to_string(timeout.count());
    const auto found = pools.find(key);
    if (found != pools.end()) {
        return found->second;
    }
    auto pool = std::make_shared<mysql::MysqlExecutorPool>(
        connectionString,
        timeout,
        maxOpenConns,
        maxIdleConns,
        connMaxIdleTime);
    pools.emplace(key, pool);
    return pool;
}

} // namespace detail
} // namespace m2energetic
