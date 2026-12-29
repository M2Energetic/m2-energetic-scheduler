#pragma once

#include "mysql_executor.hpp"

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <vector>

namespace m2energetic {
namespace mysql {

struct PoolStats {
    int openConnections = 0;
    int inUseConnections = 0;
    int idleConnections = 0;
    long long waitCount = 0;
    std::chrono::nanoseconds waitDuration{0};
    int maxOpenConnections = 0;
    long long maxIdleClosed = 0;
    long long maxIdleTimeClosed = 0;
    long long maxLifetimeClosed = 0;
};

class MysqlExecutorPool {
public:
    MysqlExecutorPool(
        std::string connectionString,
        std::chrono::seconds timeout,
        int maxOpenConnections,
        int maxIdleConnections,
        std::chrono::milliseconds maxIdleTime);
    ~MysqlExecutorPool();

    MysqlExecutorPool(const MysqlExecutorPool &) = delete;
    MysqlExecutorPool &operator=(const MysqlExecutorPool &) = delete;

    std::shared_ptr<MysqlExecutor> acquire();
    void release(std::shared_ptr<MysqlExecutor> executor);
    PoolStats stats() const;

private:
    struct IdleConnection {
        std::shared_ptr<MysqlExecutor> executor;
        std::chrono::steady_clock::time_point idleSince;
    };

    std::string connectionString;
    std::chrono::seconds timeout;
    int maxOpenConnections = 10;
    int maxIdleConnections = 1;
    std::chrono::milliseconds maxIdleTime{5000};
    int openConnections = 0;
    long long waitCount = 0;
    std::chrono::nanoseconds waitDuration{0};
    long long maxIdleClosed = 0;
    long long maxIdleTimeClosed = 0;
    mutable std::mutex mutex;
    std::condition_variable available;
    std::queue<IdleConnection> idle;
};

} // namespace mysql
} // namespace m2energetic
