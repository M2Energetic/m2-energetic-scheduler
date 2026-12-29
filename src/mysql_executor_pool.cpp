#include "mysql_executor_pool.hpp"

#include <algorithm>
#include <stdexcept>

namespace m2energetic {
namespace mysql {

MysqlExecutorPool::MysqlExecutorPool(
    std::string valueConnectionString,
    std::chrono::seconds valueTimeout,
    int valueMaxOpenConnections,
    int valueMaxIdleConnections,
    std::chrono::milliseconds valueMaxIdleTime)
    : connectionString(std::move(valueConnectionString))
    , timeout(valueTimeout)
    , maxOpenConnections(std::max(1, valueMaxOpenConnections))
    , maxIdleConnections(std::max(0, valueMaxIdleConnections))
    , maxIdleTime(std::max(std::chrono::milliseconds::zero(), valueMaxIdleTime))
{
}

MysqlExecutorPool::~MysqlExecutorPool()
{
    std::lock_guard<std::mutex> lock(mutex);
    while (!idle.empty()) {
        idle.pop();
    }
}

std::shared_ptr<MysqlExecutor> MysqlExecutorPool::acquire()
{
    std::unique_lock<std::mutex> lock(mutex);
    const auto now = std::chrono::steady_clock::now();
    while (!idle.empty()) {
        IdleConnection entry = std::move(idle.front());
        idle.pop();
        if (maxIdleTime > std::chrono::milliseconds::zero()
            && now - entry.idleSince >= maxIdleTime) {
            --openConnections;
            ++maxIdleTimeClosed;
            continue;
        }
        return entry.executor;
    }
    if (openConnections >= maxOpenConnections) {
        ++waitCount;
        const auto waitStart = std::chrono::steady_clock::now();
        while (openConnections >= maxOpenConnections) {
            available.wait(lock);
            const auto retryNow = std::chrono::steady_clock::now();
            while (!idle.empty()) {
                IdleConnection entry = std::move(idle.front());
                idle.pop();
                if (maxIdleTime > std::chrono::milliseconds::zero()
                    && retryNow - entry.idleSince >= maxIdleTime) {
                    --openConnections;
                    ++maxIdleTimeClosed;
                    continue;
                }
                waitDuration += std::chrono::duration_cast<std::chrono::nanoseconds>(
                    retryNow - waitStart);
                return entry.executor;
            }
        }
        waitDuration += std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - waitStart);
    }
    ++openConnections;
    lock.unlock();
    try {
        return std::make_shared<MysqlExecutor>(connectionString, timeout);
    } catch (...) {
        lock.lock();
        --openConnections;
        available.notify_one();
        throw;
    }
}

void MysqlExecutorPool::release(std::shared_ptr<MysqlExecutor> executor)
{
    if (!executor) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex);
    if (static_cast<int>(idle.size()) < maxIdleConnections) {
        idle.push(IdleConnection{std::move(executor), std::chrono::steady_clock::now()});
    } else {
        --openConnections;
        ++maxIdleClosed;
    }
    available.notify_one();
}

PoolStats MysqlExecutorPool::stats() const
{
    std::lock_guard<std::mutex> lock(mutex);
    PoolStats result;
    result.openConnections = openConnections;
    result.idleConnections = static_cast<int>(idle.size());
    result.inUseConnections = std::max(0, openConnections - result.idleConnections);
    result.waitCount = waitCount;
    result.waitDuration = waitDuration;
    result.maxOpenConnections = maxOpenConnections;
    result.maxIdleClosed = maxIdleClosed;
    result.maxIdleTimeClosed = maxIdleTimeClosed;
    return result;
}

} // namespace mysql
} // namespace m2energetic
