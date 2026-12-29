#pragma once

#include "mysql_executor.hpp"
#include "mysql_executor_pool.hpp"

#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace m2energetic {
namespace detail {

class MySQLPoolRegistry {
public:
    MySQLPoolRegistry(
        int maxOpenConns,
        int maxIdleConns,
        std::chrono::milliseconds connMaxIdleTime);

    std::shared_ptr<mysql::MysqlExecutorPool> get(
        const std::string &connectionString,
        std::chrono::seconds timeout);

private:
    int maxOpenConns = 10;
    int maxIdleConns = 1;
    std::chrono::milliseconds connMaxIdleTime{5000};
    std::mutex mutex;
    std::map<std::string, std::shared_ptr<mysql::MysqlExecutorPool>> pools;
};

} // namespace detail
} // namespace m2energetic
