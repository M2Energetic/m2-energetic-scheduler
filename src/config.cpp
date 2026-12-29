#include "config.hpp"

#include "text.hpp"

#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <map>
#include <stdexcept>

namespace m2energetic {
namespace detail {
namespace {

constexpr const char *EnvPrefix = "M2ENERGETIC_SCHEDULER_";

bool parseBool(const std::string &value, bool &result)
{
    if (value == "1" || value == "t" || value == "T" || value == "TRUE"
        || value == "true" || value == "True") {
        result = true;
        return true;
    }
    if (value == "0" || value == "f" || value == "F" || value == "FALSE"
        || value == "false" || value == "False") {
        result = false;
        return true;
    }
    return false;
}

bool parseInteger(const std::string &value, long long &result)
{
    if (value.empty()) {
        return false;
    }
    long long parsed = 0;
    const char *begin = value.data();
    const char *end = begin + value.size();
    const auto conversion = std::from_chars(begin, end, parsed);
    if (conversion.ec != std::errc() || conversion.ptr != end) {
        return false;
    }
    result = parsed;
    return true;
}

std::string unquoteToml(const std::string &raw, const std::string &path, std::size_t lineNumber)
{
    if (raw.size() < 2) {
        return raw;
    }
    if (raw.front() == '\'' && raw.back() == '\'') {
        return raw.substr(1, raw.size() - 2);
    }
    if (raw.front() != '"' || raw.back() != '"') {
        return raw;
    }

    std::string result;
    result.reserve(raw.size() - 2);
    for (std::size_t index = 1; index + 1 < raw.size(); ++index) {
        char current = raw[index];
        if (current != '\\') {
            result.push_back(current);
            continue;
        }
        if (++index + 1 > raw.size() - 1) {
            throw std::runtime_error(path + ":" + std::to_string(lineNumber) + ": invalid TOML escape");
        }
        current = raw[index];
        switch (current) {
            case 'b': result.push_back('\b'); break;
            case 't': result.push_back('\t'); break;
            case 'n': result.push_back('\n'); break;
            case 'f': result.push_back('\f'); break;
            case 'r': result.push_back('\r'); break;
            case '"': result.push_back('"'); break;
            case '\\': result.push_back('\\'); break;
            default:
                result.push_back(current);
                break;
        }
    }
    return result;
}

std::string stripTomlComment(const std::string &line)
{
    bool inSingle = false;
    bool inDouble = false;
    bool escaped = false;
    for (std::size_t index = 0; index < line.size(); ++index) {
        const char current = line[index];
        if (inDouble) {
            if (escaped) {
                escaped = false;
            } else if (current == '\\') {
                escaped = true;
            } else if (current == '"') {
                inDouble = false;
            }
            continue;
        }
        if (inSingle) {
            if (current == '\'') {
                inSingle = false;
            }
            continue;
        }
        if (current == '"') {
            inDouble = true;
        } else if (current == '\'') {
            inSingle = true;
        } else if (current == '#') {
            return line.substr(0, index);
        }
    }
    return line;
}

void setOption(
    SchedulerOptions &options,
    const std::string &key,
    const std::string &value,
    const std::string &source,
    std::size_t lineNumber,
    bool ignoreInvalidDuration = false)
{
    auto fail = [&](const std::string &message) {
        throw std::runtime_error(
            source + ":" + std::to_string(lineNumber) + ": " + key + " " + message);
    };

    if (key == "pipeline_concurrency") {
        long long parsed = 0;
        if (!parseInteger(value, parsed) || parsed < 1 || parsed > std::numeric_limits<int>::max()) {
            fail("must be a positive integer");
        }
        options.pipelineConcurrency = static_cast<int>(parsed);
    } else if (key == "max_materialized_queries") {
        long long parsed = 0;
        if (!parseInteger(value, parsed) || parsed < 1 || parsed > std::numeric_limits<int>::max()) {
            fail("must be a positive integer");
        }
        options.maxMaterializedQueries = static_cast<int>(parsed);
    } else if (key == "max_execution_time") {
        if (!parseDuration(value, options.maxExecutionTime) && !ignoreInvalidDuration) fail("must be a duration");
    } else if (key == "redis_cache_lifetime") {
        if (!parseDuration(value, options.redisCacheLifetime) && !ignoreInvalidDuration) fail("must be a duration");
    } else if (key == "part_cache_save_interval") {
        if (!parseDuration(value, options.partCacheSaveInterval) && !ignoreInvalidDuration) fail("must be a duration");
    } else if (key == "udp_listen_addr") {
        options.udpListenAddr = value;
    } else if (key == "udp_buffer_size") {
        long long parsed = 0;
        if (!parseInteger(value, parsed) || parsed < 1 || parsed > std::numeric_limits<int>::max()) {
            fail("must be a positive integer");
        }
        options.udpBufferSize = static_cast<int>(parsed);
    } else if (key == "tcp_listen_addr") {
        options.tcpListenAddr = value;
    } else if (key == "mysql_max_open_conns") {
        long long parsed = 0;
        if (!parseInteger(value, parsed) || parsed < 1 || parsed > std::numeric_limits<int>::max()) {
            fail("must be a positive integer");
        }
        options.mysqlMaxOpenConns = static_cast<int>(parsed);
    } else if (key == "mysql_max_idle_conns") {
        long long parsed = 0;
        if (!parseInteger(value, parsed) || parsed < 0 || parsed > std::numeric_limits<int>::max()) {
            fail("must be a non-negative integer");
        }
        options.mysqlMaxIdleConns = static_cast<int>(parsed);
    } else if (key == "mysql_conn_max_idle_time") {
        if (!parseDuration(value, options.mysqlConnMaxIdleTime) && !ignoreInvalidDuration) fail("must be a duration");
    } else if (key == "context_timeout") {
        if (!parseDuration(value, options.contextTimeout) && !ignoreInvalidDuration) fail("must be a duration");
    } else if (key == "enable_schedule_watch") {
        if (!parseBool(value, options.enableScheduleWatch) && !ignoreInvalidDuration) fail("must be a boolean");
    } else if (key == "log_print") {
        if (!parseBool(value, options.logPrint) && !ignoreInvalidDuration) fail("must be a boolean");
    } else if (key == "debug_trace") {
        if (!parseBool(value, options.debugTrace) && !ignoreInvalidDuration) fail("must be a boolean");
    } else if (key == "debug_exit_after_pipeline") {
        if (!parseBool(value, options.debugExitAfterPipeline) && !ignoreInvalidDuration) fail("must be a boolean");
    } else if (key == "debug_exit_after_time") {
        if (!parseDuration(value, options.debugExitAfterTime) && !ignoreInvalidDuration) fail("must be a duration");
    } else if (key == "debug_skip_save_part_cache") {
        if (!parseBool(value, options.debugSkipSavePartCache) && !ignoreInvalidDuration) fail("must be a boolean");
    } else if (key == "debug_output_queries_yamls") {
        if (!parseBool(value, options.debugOutputQueriesYamls) && !ignoreInvalidDuration) fail("must be a boolean");
    } else if (key == "enable_autorestart") {
        if (!parseBool(value, options.enableAutorestart) && !ignoreInvalidDuration) fail("must be a boolean");
    } else if (key == "autorestart_interval") {
        if (!parseDuration(value, options.autorestartInterval) && !ignoreInvalidDuration) fail("must be a duration");
    } else if (key == "crypt_key") {
        options.cryptKey = value;
    }
}

} // namespace

bool parseDuration(const std::string &value, std::chrono::milliseconds &result)
{
    if (value.empty()) {
        return false;
    }
    std::size_t position = 0;
    bool negative = false;
    if (value[position] == '+' || value[position] == '-') {
        negative = value[position] == '-';
        ++position;
    }
    if (position == value.size()) {
        return false;
    }

    long double totalMilliseconds = 0;
    bool any = false;
    while (position < value.size()) {
        const std::size_t numberStart = position;
        bool digits = false;
        while (position < value.size() && std::isdigit(static_cast<unsigned char>(value[position]))) {
            digits = true;
            ++position;
        }
        if (position < value.size() && value[position] == '.') {
            ++position;
            while (position < value.size() && std::isdigit(static_cast<unsigned char>(value[position]))) {
                digits = true;
                ++position;
            }
        }
        if (!digits) {
            return false;
        }
        const std::string number = value.substr(numberStart, position - numberStart);

        const std::size_t unitStart = position;
        while (position < value.size()
            && !std::isdigit(static_cast<unsigned char>(value[position]))
            && value[position] != '.' && value[position] != '+' && value[position] != '-') {
            ++position;
        }
        const std::string unit = value.substr(unitStart, position - unitStart);
        if (unit.empty()) {
            return false;
        }

        long double multiplier = 0;
        if (unit == "ns") multiplier = 0.000001L;
        else if (unit == "us" || unit == "µs" || unit == "μs") multiplier = 0.001L;
        else if (unit == "ms") multiplier = 1;
        else if (unit == "s") multiplier = 1000;
        else if (unit == "m") multiplier = 60 * 1000;
        else if (unit == "h") multiplier = 60 * 60 * 1000;
        else return false;

        try {
            totalMilliseconds += std::stold(number) * multiplier;
        } catch (...) {
            return false;
        }
        any = true;
    }
    if (!any) {
        return false;
    }
    if (negative) {
        totalMilliseconds = -totalMilliseconds;
    }
    if (totalMilliseconds > static_cast<long double>(std::numeric_limits<long long>::max())
        || totalMilliseconds < static_cast<long double>(std::numeric_limits<long long>::min())) {
        return false;
    }
    result = std::chrono::milliseconds(static_cast<long long>(totalMilliseconds));
    return true;
}

SchedulerOptions defaultSchedulerOptions()
{
    return SchedulerOptions{};
}

void loadSchedulerOptionsFile(const std::string &magentoRoot, SchedulerOptions &options)
{
    const std::string configPath = magentoRoot + "/var/energetic/scheduler/config.toml";
    std::ifstream input(configPath);
    if (!input) {
        return;
    }

    std::string line;
    std::size_t lineNumber = 0;
    bool inTopLevel = true;
    while (std::getline(input, line)) {
        ++lineNumber;
        std::string trimmed = trim(stripTomlComment(line));
        if (trimmed.empty()) {
            continue;
        }
        if (trimmed.front() == '[') {
            inTopLevel = false;
            continue;
        }
        if (!inTopLevel) {
            continue;
        }
        const std::size_t equals = trimmed.find('=');
        if (equals == std::string::npos) {
            throw std::runtime_error(configPath + ":" + std::to_string(lineNumber) + ": invalid TOML line");
        }
        const std::string key = trim(trimmed.substr(0, equals));
        const std::string rawValue = trim(trimmed.substr(equals + 1));
        const std::string value = unquoteToml(rawValue, configPath, lineNumber);
        setOption(options, key, value, configPath, lineNumber);
    }
    if (input.bad()) {
        throw std::runtime_error("failed to read scheduler config " + configPath);
    }
}

SchedulerOptions loadSchedulerOptions(const std::string &magentoRoot)
{
    SchedulerOptions options = defaultSchedulerOptions();
    const std::string configPath = magentoRoot + "/var/energetic/scheduler/config.toml";

    loadSchedulerOptionsFile(magentoRoot, options);

    // Go's scheduler applies environment overrides after TOML. Invalid values are ignored.
    const std::map<std::string, std::string> envNames = {
        {"M2ENERGETIC_SCHEDULER_PIPELINE_CONCURRENCY", "pipeline_concurrency"},
        {"M2ENERGETIC_SCHEDULER_MAX_MATERIALIZED_QUERIES", "max_materialized_queries"},
        {"M2ENERGETIC_SCHEDULER_MAX_EXECUTION_TIME", "max_execution_time"},
        {"M2ENERGETIC_SCHEDULER_REDIS_CACHE_LIFETIME", "redis_cache_lifetime"},
        {"M2ENERGETIC_SCHEDULER_PART_CACHE_SAVE_INTERVAL", "part_cache_save_interval"},
        {"M2ENERGETIC_SCHEDULER_UDP_LISTEN_ADDR", "udp_listen_addr"},
        {"M2ENERGETIC_SCHEDULER_UDP_BUFFER_SIZE", "udp_buffer_size"},
        {"M2ENERGETIC_SCHEDULER_TCP_LISTEN_ADDR", "tcp_listen_addr"},
        {"M2ENERGETIC_SCHEDULER_MYSQL_MAX_OPEN_CONNS", "mysql_max_open_conns"},
        {"M2ENERGETIC_SCHEDULER_MYSQL_MAX_IDLE_CONNS", "mysql_max_idle_conns"},
        {"M2ENERGETIC_SCHEDULER_MYSQL_CONN_MAX_IDLE_TIME", "mysql_conn_max_idle_time"},
        {"M2ENERGETIC_SCHEDULER_CONTEXT_TIMEOUT", "context_timeout"},
        {"M2ENERGETIC_SCHEDULER_ENABLE_SCHEDULE_WATCH", "enable_schedule_watch"},
        {"M2ENERGETIC_SCHEDULER_LOG_PRINT", "log_print"},
        {"M2ENERGETIC_SCHEDULER_DEBUG_TRACE", "debug_trace"},
        {"M2ENERGETIC_SCHEDULER_DEBUG_EXIT_AFTER_PIPELINE", "debug_exit_after_pipeline"},
        {"M2ENERGETIC_SCHEDULER_DEBUG_EXIT_AFTER_TIME", "debug_exit_after_time"},
        {"M2ENERGETIC_SCHEDULER_DEBUG_SKIP_SAVE_PART_CACHE", "debug_skip_save_part_cache"},
        {"M2ENERGETIC_SCHEDULER_DEBUG_OUTPUT_QUERIES_YAMLS", "debug_output_queries_yamls"},
        {"M2ENERGETIC_SCHEDULER_ENABLE_AUTORESTART", "enable_autorestart"},
        {"M2ENERGETIC_SCHEDULER_AUTORESTART_INTERVAL", "autorestart_interval"},
        {"M2ENERGETIC_SCHEDULER_CRYPT_KEY", "crypt_key"},
    };
    for (const auto &entry : envNames) {
        const char *value = std::getenv(entry.first.c_str());
        if (value == nullptr) {
            continue;
        }
        try {
            setOption(options, entry.second, value, entry.first, 0, true);
        } catch (...) {
            // Go logs invalid env values and keeps the previously loaded value.
        }
    }

    if (options.maxMaterializedQueries <= 0) {
        throw std::runtime_error(
            "max_materialized_queries must be positive, got "
            + std::to_string(options.maxMaterializedQueries));
    }
    if (options.cryptKey.empty()) {
        throw std::runtime_error(
            "crypt_key is required but not set (checked config file " + configPath
            + " and env " + EnvPrefix + "CRYPT_KEY)");
    }
    return options;
}

} // namespace detail
} // namespace m2energetic
