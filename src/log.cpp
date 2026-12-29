#include "log.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <iostream>
#include <mutex>

namespace m2energetic {
namespace detail {
namespace {

std::mutex logMutex;

} // namespace

std::string logTimestamp()
{
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(
        now.time_since_epoch()) % 1000000;
    std::tm local{};
    localtime_r(&time, &local);
    char buffer[64];
    std::strftime(buffer, sizeof(buffer), "%Y/%m/%d %H:%M:%S", &local);
    char result[80];
    std::snprintf(
        result,
        sizeof(result),
        "%s.%06lld",
        buffer,
        static_cast<long long>(micros.count()));
    return result;
}

void logLine(const std::string &message)
{
    std::lock_guard<std::mutex> lock(logMutex);
    std::cerr << logTimestamp() << ' ' << message << '\n';
}

} // namespace detail
} // namespace m2energetic
