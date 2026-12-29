#include "autorestart.hpp"

#include "hash.hpp"
#include "log.hpp"
#include "scheduler_identity.hpp"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>
#include <thread>
#include <mutex>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace m2energetic {
namespace detail {
namespace {

std::string fileHash(const fs::path &path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    const std::string content((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    return hashStringHex(content, "md5");
}

} // namespace

AutorestartManager::AutorestartManager(
    std::string root,
    std::chrono::milliseconds value,
    int argc,
    char **argv)
    : magentoRoot(std::move(root))
    , interval(value)
    , originalArgc(argc)
    , originalArgv(argv)
{
}

AutorestartManager::~AutorestartManager()
{
    stopWatcher();
    if (lockFd >= 0) {
        ::close(lockFd);
    }
}

bool AutorestartManager::isManaged() const
{
    const char *managed = std::getenv("M2ENERGETIC_SCHEDULER_MANAGED");
    return managed != nullptr && std::string(managed) == "1";
}

void AutorestartManager::acquireLock()
{
    const fs::path schedulerDir = fs::path(magentoRoot) / "var" / "energetic" / "scheduler";
    std::error_code error;
    fs::create_directories(schedulerDir, error);
    if (error) {
        throw std::runtime_error("failed to create scheduler directory: " + error.message());
    }
    const fs::path lockPath = schedulerDir / "process.lock";
    const char *inherited = std::getenv("M2ENERGETIC_SCHEDULER_LOCK_FD");
    if (inherited != nullptr && *inherited != '\0') {
        lockFd = std::atoi(inherited);
        ::unsetenv("M2ENERGETIC_SCHEDULER_LOCK_FD");
        if (lockFd < 0) {
            throw std::runtime_error("invalid M2ENERGETIC_SCHEDULER_LOCK_FD");
        }
        return;
    }
    lockFd = ::open(lockPath.c_str(), O_CREAT | O_RDWR, 0644);
    if (lockFd < 0) {
        throw std::runtime_error("failed to open process lock file: " + std::string(std::strerror(errno)));
    }
    if (::flock(lockFd, LOCK_EX | LOCK_NB) != 0) {
        ::close(lockFd);
        lockFd = -1;
        throw std::runtime_error("scheduler is already running (process lock held)");
    }
    const int flags = ::fcntl(lockFd, F_GETFD, 0);
    if (flags >= 0) {
        ::fcntl(lockFd, F_SETFD, flags & ~FD_CLOEXEC);
    }
}

void AutorestartManager::writePid()
{
    const fs::path pidPath = fs::path(magentoRoot) / "var" / "energetic" / "scheduler" / "process.pid";
    std::ofstream output(pidPath, std::ios::trunc);
    output << ::getpid() << '\n';
    if (!output) {
        throw std::runtime_error("failed to write PID file " + pidPath.string());
    }
}

std::string AutorestartManager::executableHash() const
{
    return detail::executableHash();
}

std::string AutorestartManager::configHash() const
{
    return fileHash(fs::path(magentoRoot) / "var" / "energetic" / "scheduler" / "config.toml");
}

void AutorestartManager::startWatcher()
{
    if (interval <= std::chrono::milliseconds::zero() || watcherThread.joinable()) {
        return;
    }
    watcherThread = std::thread([this]() { watch(); });
}

void AutorestartManager::stopWatcher()
{
    stop.store(true);
    if (watcherThread.joinable() && watcherThread.get_id() != std::this_thread::get_id()) {
        watcherThread.join();
    }
}

void AutorestartManager::watch()
{
    std::string executable = executableHash();
    std::string config = configHash();
    while (!stop.load()) {
        std::this_thread::sleep_for(interval);
        if (stop.load()) {
            break;
        }
        const std::string newExecutable = executableHash();
        if (newExecutable != executable) {
            logLine("autorestart: executable hash changed from " + executable
                + " to " + newExecutable + ", restarting");
            execSelf();
            return;
        }
        const std::string newConfig = configHash();
        if (newConfig != config) {
            logLine("autorestart: config hash changed from " + config
                + " to " + newConfig + ", restarting");
            execSelf();
            return;
        }
    }
}

void AutorestartManager::execSelf()
{
    logLine("autorestart: exec " + detail::executablePath());
    writePid();
    const std::string fd = std::to_string(lockFd);
    ::setenv("M2ENERGETIC_SCHEDULER_LOCK_FD", fd.c_str(), 1);
    const std::string path = detail::executablePath();
    if (path.empty()) {
        return;
    }
    char **arguments = originalArgv;
    std::vector<char *> fallback;
    if (arguments == nullptr || originalArgc <= 0) {
        fallback.push_back(const_cast<char *>(path.c_str()));
        fallback.push_back(nullptr);
        arguments = fallback.data();
    }
    ::execv(path.c_str(), arguments);
    logLine(std::string("autorestart: exec failed: ") + std::strerror(errno));
}

} // namespace detail
} // namespace m2energetic
