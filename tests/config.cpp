#include "config.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void assertTrue(bool condition, const std::string &message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void testDefaults()
{
    const auto options = m2energetic::detail::defaultSchedulerOptions();
    assertTrue(options.pipelineConcurrency == 4, "pipeline concurrency default");
    assertTrue(options.maxMaterializedQueries == 10000, "materialized limit default");
    assertTrue(options.maxExecutionTime == std::chrono::milliseconds(10000), "max execution default");
    assertTrue(options.redisCacheLifetime == std::chrono::milliseconds(100000), "redis lifetime default");
    assertTrue(options.partCacheSaveInterval == std::chrono::milliseconds(20), "part interval default");
    assertTrue(options.udpListenAddr == "127.0.0.1:9456", "udp listen default");
    assertTrue(options.tcpListenAddr == "127.0.0.1:9456", "tcp listen default");
    assertTrue(options.mysqlMaxOpenConns == 10, "mysql open default");
    assertTrue(options.mysqlMaxIdleConns == 1, "mysql idle default");
    assertTrue(options.mysqlConnMaxIdleTime == std::chrono::milliseconds(5000), "mysql idle time default");
    assertTrue(options.contextTimeout == std::chrono::milliseconds(120000), "context timeout default");
    assertTrue(options.enableScheduleWatch, "schedule watch default");
    assertTrue(options.enableAutorestart, "autorestart default");
    assertTrue(options.autorestartInterval == std::chrono::milliseconds(5000), "autorestart interval default");
}

void testDurationParsing()
{
    std::chrono::milliseconds duration;
    assertTrue(m2energetic::detail::parseDuration("1500ms", duration), "ms duration");
    assertTrue(duration == std::chrono::milliseconds(1500), "ms duration value");
    assertTrue(m2energetic::detail::parseDuration("2m", duration), "minute duration");
    assertTrue(duration == std::chrono::milliseconds(120000), "minute duration value");
    assertTrue(m2energetic::detail::parseDuration("1h2m3.5s", duration), "compound duration");
    assertTrue(duration == std::chrono::milliseconds(3723500), "compound duration value");
    assertTrue(!m2energetic::detail::parseDuration("not-a-duration", duration), "invalid duration");
}

void testTomlAndEnvironment()
{
    const auto root = std::filesystem::temp_directory_path() / "m2energetic-config-test";
    std::filesystem::create_directories(root / "var/energetic/scheduler");
    std::ofstream config(root / "var/energetic/scheduler/config.toml");
    config << "pipeline_concurrency = 7\n"
           << "max_materialized_queries = 321\n"
           << "max_execution_time = \"1500ms\"\n"
           << "redis_cache_lifetime = \"2m\"\n"
           << "udp_listen_addr = \"127.0.0.1:9999\"\n"
           << "enable_schedule_watch = false\n"
           << "crypt_key = \"abc\"\n";
    config.close();
    setenv("M2ENERGETIC_SCHEDULER_PIPELINE_CONCURRENCY", "9", 1);
    setenv("M2ENERGETIC_SCHEDULER_MAX_EXECUTION_TIME", "3s", 1);
    setenv("M2ENERGETIC_SCHEDULER_ENABLE_SCHEDULE_WATCH", "true", 1);
    const auto options = m2energetic::detail::loadSchedulerOptions(root.string());
    assertTrue(options.pipelineConcurrency == 9, "environment must override TOML");
    assertTrue(options.maxMaterializedQueries == 321, "TOML materialized limit");
    assertTrue(options.maxExecutionTime == std::chrono::milliseconds(3000), "environment duration override");
    assertTrue(options.redisCacheLifetime == std::chrono::milliseconds(120000), "TOML duration");
    assertTrue(options.udpListenAddr == "127.0.0.1:9999", "TOML string");
    assertTrue(options.enableScheduleWatch, "environment bool override");
    assertTrue(options.cryptKey == "abc", "TOML crypt key");
    unsetenv("M2ENERGETIC_SCHEDULER_PIPELINE_CONCURRENCY");
    unsetenv("M2ENERGETIC_SCHEDULER_MAX_EXECUTION_TIME");
    unsetenv("M2ENERGETIC_SCHEDULER_ENABLE_SCHEDULE_WATCH");
    std::filesystem::remove_all(root);
}

} // namespace

int main()
{
    try {
        testDefaults();
        testDurationParsing();
        testTomlAndEnvironment();
    } catch (const std::exception &exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "M2EnergeticScheduler config tests passed\n";
    return EXIT_SUCCESS;
}
