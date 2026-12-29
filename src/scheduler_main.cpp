#include "scheduler_main.hpp"

#include "blueprint.hpp"
#include "config.hpp"
#include "crypto.hpp"
#include "autorestart.hpp"
#include "hash.hpp"
#include "json.hpp"
#include "log.hpp"
#include "message_types.hpp"
#include "mysql_pool.hpp"
#include "redis_client.hpp"
#include "redis_pool.hpp"
#include "root.hpp"
#include "scheduler_identity.hpp"
#include "schedule_loader.hpp"
#include "text.hpp"
#include "trigger_executor.hpp"
#include "trigger_payload.hpp"
#include "yaml.hpp"

#include <arpa/inet.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace m2energetic {
namespace detail {
namespace {

std::atomic<bool> stopRequested{false};
std::atomic<bool> reloadRequested{false};
std::atomic<bool> debugExitRequested{false};
std::atomic<int> globalUdpFd{-1};
std::atomic<int> globalTcpFd{-1};
std::mutex debugExitMutex;
std::string debugExitReason;

void signalHandler(int signal)
{
    if (signal == SIGUSR1) {
        reloadRequested.store(true);
    } else {
        stopRequested.store(true);
    }
}

std::string isoNow()
{
    return logTimestamp();
}

class DebugTraceFile {
public:
    explicit DebugTraceFile(bool enabled)
    {
        if (!enabled) {
            return;
        }
        output.open("trace.out", std::ios::binary | std::ios::trunc);
        if (!output) {
            throw std::runtime_error("failed to create trace file");
        }
        write("trace start\n");
    }
    ~DebugTraceFile()
    {
        if (output.is_open()) {
            write("trace stop\n");
            output.close();
        }
    }
    void write(const std::string &message)
    {
        if (!output.is_open()) {
            return;
        }
        output << isoNow() << ' ' << message << '\n';
        output.flush();
    }
private:
    std::ofstream output;
};

void redirectOutput(const fs::path &energeticDir)
{
    std::error_code error;
    fs::create_directories(energeticDir / "scheduler", error);
    if (error) {
        throw std::runtime_error("failed to create scheduler directory: " + error.message());
    }
    const fs::path logPath = energeticDir / "scheduler" / "process.log";
    const int fd = ::open(logPath.c_str(), O_CREAT | O_WRONLY | O_APPEND, 0644);
    if (fd < 0) {
        throw std::runtime_error("failed to open log file " + logPath.string() + ": " + std::strerror(errno));
    }
    if (::dup2(fd, STDOUT_FILENO) < 0 || ::dup2(fd, STDERR_FILENO) < 0) {
        const std::string errorText = std::strerror(errno);
        ::close(fd);
        throw std::runtime_error("failed to redirect scheduler output: " + errorText);
    }
    ::close(fd);
}

std::string fileHash(const fs::path &path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    std::string content((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    return hashStringHex(content, "md5");
}

struct ListenerAddress {
    std::string host;
    std::string port;
};

ListenerAddress parseListenAddress(const std::string &value)
{
    if (!value.empty() && value.front() == '[') {
        const std::size_t close = value.find(']');
        if (close == std::string::npos || close + 2 > value.size() || value[close + 1] != ':') {
            throw std::runtime_error("invalid listen address " + value);
        }
        return ListenerAddress{value.substr(1, close - 1), value.substr(close + 2)};
    }
    const std::size_t separator = value.rfind(':');
    if (separator == std::string::npos) {
        throw std::runtime_error("invalid listen address " + value);
    }
    return ListenerAddress{value.substr(0, separator), value.substr(separator + 1)};
}

int createSocket(const std::string &address, int type)
{
    const ListenerAddress parsed = parseListenAddress(address);
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = type;
    hints.ai_flags = AI_PASSIVE;
    addrinfo *result = nullptr;
    const int status = ::getaddrinfo(
        parsed.host.empty() ? nullptr : parsed.host.c_str(),
        parsed.port.c_str(),
        &hints,
        &result);
    if (status != 0) {
        throw std::runtime_error("failed to resolve listen address " + address + ": " + gai_strerror(status));
    }
    int fd = -1;
    for (addrinfo *entry = result; entry != nullptr; entry = entry->ai_next) {
        fd = ::socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
        if (fd < 0) {
            continue;
        }
        int reuse = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        // Sockets must not survive execv() during autorestart; the new process
        // binds the same listen addresses.
        const int fdFlags = ::fcntl(fd, F_GETFD, 0);
        if (fdFlags >= 0) {
            ::fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC);
        }
        if (::bind(fd, entry->ai_addr, entry->ai_addrlen) == 0) {
            break;
        }
        ::close(fd);
        fd = -1;
    }
    ::freeaddrinfo(result);
    if (fd < 0) {
        throw std::runtime_error("failed to bind " + address + ": " + std::strerror(errno));
    }
    return fd;
}

std::string remoteAddress(const sockaddr_storage &address)
{
    char host[NI_MAXHOST];
    char service[NI_MAXSERV];
    if (::getnameinfo(
            reinterpret_cast<const sockaddr *>(&address),
            sizeof(address),
            host,
            sizeof(host),
            service,
            sizeof(service),
            NI_NUMERICHOST | NI_NUMERICSERV) != 0) {
        return "unknown";
    }
    return std::string(host) + ":" + service;
}

std::string readTcpPayload(int fd, std::size_t maximum)
{
    std::string result;
    char buffer[8192];
    while (true) {
        const ssize_t received = ::recv(fd, buffer, sizeof(buffer), 0);
        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            throw std::runtime_error(std::string("failed to read TCP payload: ") + std::strerror(errno));
        }
        if (received == 0) {
            break;
        }
        result.append(buffer, static_cast<std::size_t>(received));
        if (result.size() > maximum) {
            throw std::runtime_error(
                "tcp message exceeds " + std::to_string(maximum) + " bytes");
        }
    }
    return result;
}

void writeTcpResponse(int fd, const std::string &response)
{
    std::size_t offset = 0;
    while (offset < response.size()) {
        const ssize_t sent = ::send(fd, response.data() + offset, response.size() - offset, MSG_NOSIGNAL);
        if (sent < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        offset += static_cast<std::size_t>(sent);
    }
}

class ScheduleRegistry {
public:
    explicit ScheduleRegistry(std::string rootPath)
        : root(std::move(rootPath))
    {
    }

    void load()
    {
        ScheduleSnapshot snapshot = loadSchedules(root);
        CompiledBlueprint built = buildBlueprint(std::move(snapshot));
        std::lock_guard<std::mutex> lock(mutex);
        blueprint = std::make_shared<CompiledBlueprint>(std::move(built));
    }

    std::shared_ptr<const CompiledBlueprint> current() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!blueprint) {
            throw std::runtime_error("schedules are not loaded");
        }
        return blueprint;
    }

    // Full paths of loaded schedules grouped by variation ("" = default
    // schedules directory), each group sorted, like Go's
    // getAvailableSchedulesForDir().
    std::map<std::string, std::vector<std::string>> pathsByVariation() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        std::map<std::string, std::vector<std::string>> result;
        if (!blueprint) {
            return result;
        }
        for (const CompiledSchedule &schedule : blueprint->schedules) {
            result[schedule.variation].push_back(schedule.path);
        }
        for (auto &entry : result) {
            std::sort(entry.second.begin(), entry.second.end());
        }
        return result;
    }

private:
    std::string root;
    mutable std::mutex mutex;
    std::shared_ptr<CompiledBlueprint> blueprint;
};

using RedisRegistry = RedisPoolRegistry;
using MySqlRegistry = MySQLPoolRegistry;

std::string joinLines(const std::vector<std::string> &values)
{
    std::string result;
    for (std::size_t index = 0; index < values.size(); ++index) {
        if (index != 0) {
            result.push_back('\n');
        }
        result += values[index];
    }
    return result;
}

// Mirrors Go's startup logging: "loaded schedules:\n<paths>" for the default
// schedules directory and "loaded variation %q schedules:\n<paths>" per
// variation, each group sorted.
void logLoadedSchedules(
    const std::map<std::string, std::vector<std::string>> &byVariation,
    const std::string &defaultPrefix = "loaded schedules:",
    bool includeVariations = true)
{
    const auto defaultGroup = byVariation.find("");
    if (defaultGroup != byVariation.end()) {
        logLine(defaultPrefix + "\n" + joinLines(defaultGroup->second));
    } else {
        // Go logs the header unconditionally, even with no default schedules.
        logLine(defaultPrefix);
    }
    if (!includeVariations) {
        return;
    }
    for (const auto &entry : byVariation) {
        if (entry.first.empty()) {
            continue;
        }
        logLine(
            "loaded variation \"" + entry.first + "\" schedules:\n"
            + joinLines(entry.second));
    }
}

struct SchedulerRuntimeState {
    std::string root;
    mutable std::mutex optionsMutex;
    std::shared_ptr<SchedulerOptions> options;
    ScheduleRegistry schedules;
    RedisRegistry redisClients;
    MySqlRegistry mysqlClients;

    SchedulerRuntimeState(std::string rootPath, const SchedulerOptions &initialOptions)
        : root(std::move(rootPath))
        , options(std::make_shared<SchedulerOptions>(initialOptions))
        , schedules(root)
        , mysqlClients(
            initialOptions.mysqlMaxOpenConns,
            initialOptions.mysqlMaxIdleConns,
            initialOptions.mysqlConnMaxIdleTime)
    {
    }

    SchedulerOptions currentOptions() const
    {
        std::lock_guard<std::mutex> lock(optionsMutex);
        return *options;
    }

    void replaceOptions(const SchedulerOptions &newOptions)
    {
        std::lock_guard<std::mutex> lock(optionsMutex);
        options = std::make_shared<SchedulerOptions>(newOptions);
    }
};

std::string scheduleDirectorySignature(const std::string &root)
{
    namespace fs = std::filesystem;
    const fs::path varPath = fs::path(root) / "var" / "energetic";
    std::string signature;
    std::error_code error;
    for (const char *directoryName : {"schedules", "schedules_variations"}) {
        const fs::path directory = varPath / directoryName;
        if (!fs::exists(directory, error)) {
            signature += directoryName;
            signature += ":missing;";
            continue;
        }
        std::vector<fs::path> files;
        fs::recursive_directory_iterator iterator(
            directory, fs::directory_options::skip_permission_denied, error);
        const fs::recursive_directory_iterator end;
        while (iterator != end) {
            if (error) {
                break;
            }
            if (iterator->is_regular_file(error)) {
                const std::string extension = iterator->path().extension().string();
                if (extension == ".yaml" || extension == ".yml") {
                    files.push_back(iterator->path());
                }
            }
            iterator.increment(error);
        }
        std::sort(files.begin(), files.end());
        for (const fs::path &file : files) {
            std::error_code fileError;
            const auto size = fs::file_size(file, fileError);
            const auto mtime = fs::last_write_time(file, fileError);
            signature += file.string();
            signature += ':';
            signature += std::to_string(fileError ? 0 : static_cast<unsigned long long>(size));
            signature += ':';
            signature += std::to_string(fileError ? 0 : static_cast<long long>(mtime.time_since_epoch().count()));
            signature += ';';
        }
    }
    return signature;
}

void requestDebugExit(const std::string &reason)
{
    {
        std::lock_guard<std::mutex> lock(debugExitMutex);
        debugExitReason = reason;
    }
    debugExitRequested.store(true);
    stopRequested.store(true);
    const int udp = globalUdpFd.exchange(-1);
    const int tcp = globalTcpFd.exchange(-1);
    if (udp >= 0) {
        ::shutdown(udp, SHUT_RDWR);
        ::close(udp);
    }
    if (tcp >= 0) {
        ::shutdown(tcp, SHUT_RDWR);
        ::close(tcp);
    }
}

void processMessage(
    SchedulerRuntimeState &runtime,
    const std::string &remote,
    const std::string &encryptedPayload,
    int tcpFd,
    bool triggerTransport,
    std::chrono::steady_clock::time_point receivedAt)
{
    const SchedulerOptions options = runtime.currentOptions();
    try {
        const std::string rawPayload = decryptTriggerPayload(encryptedPayload, options.cryptKey);
        const ParsedMessage message = parseMessage(rawPayload);
        if (isTriggerMessageType(message.type) != triggerTransport) {
            logLine(
                "message type \"" + message.type + "\" from " + remote
                + " must use " + requiredTransport(message.type));
            return;
        }
        if (!triggerTransport) {
            if (!defaultMessageHandlerRegistry().hasHandler(message.type)) {
                throw std::runtime_error(
                    "Handler not registered for message type \"" + message.type
                    + "\" from " + remote);
            }
            const std::string response = handleMessage(
                message,
                runtime.root,
                remote,
                std::chrono::duration_cast<std::chrono::seconds>(options.contextTimeout),
                options.logPrint);
            if (tcpFd >= 0) {
                writeTcpResponse(tcpFd, response);
            }
            return;
        }

        const YamlNode parsed = parseJson(rawPayload);
        const TriggerPayload payload = parseTriggerPayload(&parsed);
        auto blueprint = runtime.schedules.current();
        std::shared_ptr<RedisClient> redis;
        if (!options.debugSkipSavePartCache) {
            if (!payload.redisConnection.has_value()) {
                throw std::runtime_error("redis_connection is required in trigger payload");
            }
            const RedisConnection &connection = *payload.redisConnection;
            RedisClientOptions redisOptions;
            redisOptions.network = connection.network;
            redisOptions.address = connection.address;
            redisOptions.port = connection.port;
            redisOptions.password = connection.password;
            redisOptions.database = static_cast<int>(connection.database);
            redis = runtime.redisClients.get(redisOptions);
        }
        const std::chrono::seconds queryTimeout = std::chrono::duration_cast<std::chrono::seconds>(
            options.maxExecutionTime > std::chrono::milliseconds::zero()
                ? options.maxExecutionTime
                : std::chrono::milliseconds(10000));
        if (options.logPrint) {
            logLine("getting shared MySQL connection pool");
        }
        auto mysqlPool = runtime.mysqlClients.get(payload.mysqlConnection, queryTimeout);
        const TriggerExecutionResult result = executeTrigger(
            *blueprint,
            payload,
            runtime.root,
            options,
            redis.get(),
            mysqlPool.get(),
            remote);
        const double elapsedSeconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - receivedAt).count();
        if (options.logPrint) {
            if (mysqlPool != nullptr) {
                const mysql::PoolStats stats = mysqlPool->stats();
                logLine(
                    "mysql pool stats for " + remote
                    + ": open=" + std::to_string(stats.openConnections)
                    + " in_use=" + std::to_string(stats.inUseConnections)
                    + " idle=" + std::to_string(stats.idleConnections)
                    + " wait_count=" + std::to_string(stats.waitCount)
                    + " wait_duration=" + std::to_string(stats.waitDuration.count()) + "ns"
                    + " max_open=" + std::to_string(stats.maxOpenConnections)
                    + " max_idle_closed=" + std::to_string(stats.maxIdleClosed)
                    + " max_idle_time_closed=" + std::to_string(stats.maxIdleTimeClosed)
                    + " max_lifetime_closed=" + std::to_string(stats.maxLifetimeClosed));
            }
            logLine(
                "pipeline finished for " + remote + " in "
                + std::to_string(elapsedSeconds) + " seconds");
            logLine("");
        }
        if (options.debugExitAfterPipeline) {
            requestDebugExit("pipeline finished for " + remote);
        }
    } catch (const std::exception &exception) {
        logLine("message handling error for " + remote + ": " + exception.what());
    }
}

} // namespace

int runSchedulerDaemon(int argc, char **argv)
{
    static_cast<void>(argc);
    static_cast<void>(argv);
    try {
        const std::string root = discoverMagentoRoot();
        const fs::path energeticDir = fs::path(root) / "var" / "energetic";
        redirectOutput(energeticDir);

        const SchedulerOptions options = loadSchedulerOptions(root);
        DebugTraceFile debugTrace(options.debugTrace);
        struct sigaction action{};
        action.sa_handler = signalHandler;
        sigemptyset(&action.sa_mask);
        action.sa_flags = 0;
        ::sigaction(SIGINT, &action, nullptr);
        ::sigaction(SIGTERM, &action, nullptr);
        ::sigaction(SIGUSR1, &action, nullptr);
        ::signal(SIGPIPE, SIG_IGN);

        AutorestartManager autorestart(root, options.autorestartInterval, argc, argv);
        if (options.enableAutorestart) {
            autorestart.acquireLock();
            autorestart.writePid();
            const std::string label = autorestart.isManaged() ? "managed" : "standalone";
            const std::string configHash = autorestart.configHash();
            if (configHash.empty()) {
                logLine(
                    "autorestart: initialized (" + label + "), executable hash "
                    + autorestart.executableHash() + ", no config file");
            } else {
                logLine(
                    "autorestart: initialized (" + label + "), executable hash "
                    + autorestart.executableHash() + ", config hash " + configHash);
            }
        }

        auto runtime = std::make_shared<SchedulerRuntimeState>(root, options);
        try {
            runtime->schedules.load();
            logLoadedSchedules(runtime->schedules.pathsByVariation());
        } catch (const std::exception &exception) {
            if (options.enableScheduleWatch) {
                logLine(std::string("schedule directory is empty or was missing, waiting for schedules to appear: ") + exception.what());
            } else {
                throw;
            }
        }

        const int udpFd = createSocket(options.udpListenAddr, SOCK_DGRAM);
        globalUdpFd.store(udpFd);
        logLine("listening for UDP triggers on " + options.udpListenAddr);
        const int tcpFd = createSocket(options.tcpListenAddr, SOCK_STREAM);
        if (::listen(tcpFd, 128) != 0) {
            ::close(udpFd);
            ::close(tcpFd);
            throw std::runtime_error("failed to listen on TCP address");
        }
        globalTcpFd.store(tcpFd);
        logLine("listening for TCP messages on " + options.tcpListenAddr);

        if (options.enableAutorestart) {
            autorestart.startWatcher();
        }
        if (options.debugExitAfterTime > std::chrono::milliseconds::zero()) {
            const auto delay = options.debugExitAfterTime;
            std::thread([delay]() {
                std::this_thread::sleep_for(delay);
                requestDebugExit("time limit reached after " + std::to_string(delay.count()) + "ms");
            }).detach();
        }

        std::thread scheduleWatchThread;
        if (!options.enableScheduleWatch) {
            logLine("schedule watch disabled");
        }
        if (options.enableScheduleWatch) {
            scheduleWatchThread = std::thread([runtime, root]() {
                std::string signature = scheduleDirectorySignature(root);
                while (!stopRequested.load()) {
                    std::this_thread::sleep_for(std::chrono::seconds(5));
                    if (stopRequested.load()) {
                        break;
                    }
                    const std::string currentSignature = scheduleDirectorySignature(root);
                    if (currentSignature != signature) {
                        signature = currentSignature;
                        reloadRequested.store(true);
                    }
                }
            });
        }
        std::thread tcpThread([runtime, tcpFd, options]() {
            while (!stopRequested.load()) {
                sockaddr_storage address{};
                socklen_t length = sizeof(address);
                const int client = ::accept(tcpFd, reinterpret_cast<sockaddr *>(&address), &length);
                if (client < 0) {
                    if (errno == EINTR && !stopRequested.load()) {
                        continue;
                    }
                    break;
                }
                std::thread([runtime, client, address]() {
                    const std::string remote = remoteAddress(address);
                    try {
                        const SchedulerOptions current = runtime->currentOptions();
                        const std::string payload = readTcpPayload(client, static_cast<std::size_t>(current.udpBufferSize));
                        const auto receivedAt = std::chrono::steady_clock::now();
                        if (current.logPrint) {
                            logLine("received tcp message from " + remote + ": " + std::to_string(payload.size()) + " bytes");
                        }
                        processMessage(*runtime, remote, payload, client, false, receivedAt);
                    } catch (const std::exception &exception) {
                        logLine("failed to read tcp message from " + remote + ": " + exception.what());
                    }
                    ::close(client);
                }).detach();
            }
        });

        std::vector<char> buffer(static_cast<std::size_t>(options.udpBufferSize));
        while (!stopRequested.load()) {
            if (reloadRequested.exchange(false)) {
                logLine("reload: received SIGUSR1, reloading config and schedules");
                try {
                    const SchedulerOptions reloaded = loadSchedulerOptions(root);
                    runtime->replaceOptions(reloaded);
                    logLine("reload: config reloaded successfully");
                } catch (const std::exception &exception) {
                    logLine("reload: failed to reload config: " + std::string(exception.what()));
                }
                try {
                    runtime->schedules.load();
                    logLoadedSchedules(
                        runtime->schedules.pathsByVariation(),
                        "reload: schedules reloaded:",
                        false);
                } catch (const std::exception &exception) {
                    logLine("reload: failed to reload schedules: " + std::string(exception.what()));
                }
            }
            pollfd descriptor{};
            descriptor.fd = udpFd;
            descriptor.events = POLLIN;
            const int pollResult = ::poll(&descriptor, 1, 500);
            if (pollResult < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (pollResult == 0) {
                continue;
            }
            if ((descriptor.revents & POLLIN) == 0) {
                break;
            }
            sockaddr_storage address{};
            socklen_t length = sizeof(address);
            const ssize_t received = ::recvfrom(
                udpFd,
                buffer.data(),
                buffer.size(),
                0,
                reinterpret_cast<sockaddr *>(&address),
                &length);
            if (received < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            const std::string remote = remoteAddress(address);
            const std::string payload(buffer.data(), static_cast<std::size_t>(received));
            const auto receivedAt = std::chrono::steady_clock::now();
            if (runtime->currentOptions().logPrint) {
                logLine("received udp message from " + remote + ": " + std::to_string(payload.size()) + " bytes");
            }
            std::thread([runtime, remote, payload, receivedAt]() {
                processMessage(*runtime, remote, payload, -1, true, receivedAt);
            }).detach();
        }

        stopRequested.store(true);
        const bool ownsUdp = globalUdpFd.exchange(-1) >= 0;
        const bool ownsTcp = globalTcpFd.exchange(-1) >= 0;
        if (ownsTcp) {
            ::shutdown(tcpFd, SHUT_RDWR);
            ::close(tcpFd);
        }
        if (ownsUdp) {
            ::close(udpFd);
        }
        if (tcpThread.joinable()) {
            tcpThread.join();
        }
        if (scheduleWatchThread.joinable()) {
            scheduleWatchThread.join();
        }
        if (debugExitRequested.load()) {
            std::string reason;
            {
                std::lock_guard<std::mutex> lock(debugExitMutex);
                reason = debugExitReason;
            }
            if (!reason.empty() && runtime->currentOptions().logPrint) {
                logLine("debug exit requested: " + reason);
            }
        }
        return 0;
    } catch (const std::exception &exception) {
        logLine("scheduler fatal error: " + std::string(exception.what()));
        return 1;
    }
}

} // namespace detail
} // namespace m2energetic
