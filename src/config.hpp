#pragma once

#include <chrono>
#include <string>

namespace m2energetic {
namespace detail {

struct SchedulerOptions {
    int pipelineConcurrency = 4;
    int maxMaterializedQueries = 10000;
    std::chrono::milliseconds maxExecutionTime{10000};
    std::chrono::milliseconds redisCacheLifetime{100000};
    std::chrono::milliseconds partCacheSaveInterval{20};
    std::string udpListenAddr = "127.0.0.1:9456";
    int udpBufferSize = 65507;
    std::string tcpListenAddr = "127.0.0.1:9456";
    int mysqlMaxOpenConns = 10;
    int mysqlMaxIdleConns = 1;
    std::chrono::milliseconds mysqlConnMaxIdleTime{5000};
    std::chrono::milliseconds contextTimeout{120000};
    bool enableScheduleWatch = true;
    bool logPrint = false;
    bool debugTrace = false;
    bool debugExitAfterPipeline = false;
    std::chrono::milliseconds debugExitAfterTime{0};
    bool debugSkipSavePartCache = false;
    bool debugOutputQueriesYamls = false;
    bool enableAutorestart = true;
    std::chrono::milliseconds autorestartInterval{5000};
    std::string cryptKey;
};

SchedulerOptions defaultSchedulerOptions();
// Loads all top-level TOML settings into options without applying env overrides
// or validating required values. Missing files are ignored.
void loadSchedulerOptionsFile(const std::string &magentoRoot, SchedulerOptions &options);
SchedulerOptions loadSchedulerOptions(const std::string &magentoRoot);

// Parses a Go time.ParseDuration compatible duration. Returns false on invalid input.
bool parseDuration(const std::string &value, std::chrono::milliseconds &result);

} // namespace detail
} // namespace m2energetic

