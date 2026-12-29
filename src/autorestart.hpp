#pragma once

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

namespace m2energetic {
namespace detail {

class AutorestartManager {
public:
    AutorestartManager(std::string magentoRoot, std::chrono::milliseconds interval, int argc = 0, char **argv = nullptr);
    ~AutorestartManager();

    AutorestartManager(const AutorestartManager &) = delete;
    AutorestartManager &operator=(const AutorestartManager &) = delete;

    void acquireLock();
    void writePid();
    void startWatcher();
    void stopWatcher();
    bool isManaged() const;
    std::string executableHash() const;
    std::string configHash() const;

private:
    std::string magentoRoot;
    std::chrono::milliseconds interval;
    int lockFd = -1;
    std::atomic<bool> stop{false};
    std::thread watcherThread;
    void watch();
    void execSelf();
    std::string executablePath;
    std::string configPath;
    int originalArgc = 0;
    char **originalArgv = nullptr;
};

} // namespace detail
} // namespace m2energetic
