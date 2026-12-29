#pragma once

#include <cstddef>
#include <mutex>
#include <optional>
#include <string>

namespace m2energetic {
namespace detail {

struct RedisClientOptions {
    std::string network = "tcp";
    std::string address;
    int port = 6379;
    std::string password;
    int database = 0;
};

class RedisClient {
public:
    explicit RedisClient(RedisClientOptions options);
    ~RedisClient();

    RedisClient(const RedisClient &) = delete;
    RedisClient &operator=(const RedisClient &) = delete;

    void connect();
    void close();

    std::optional<std::string> get(const std::string &key);
    std::optional<std::string> hget(const std::string &key, const std::string &field);
    void set(const std::string &key, const std::string &value, long long ttlMilliseconds = 0);

private:
    RedisClientOptions options;
    mutable std::mutex mutex;
    int socketFd = -1;
    std::string readBuffer;
    std::size_t readOffset = 0;

    void sendCommand(const std::string &command, const std::string *arguments, std::size_t argumentCount);
    void ensureConnected();
    void authenticate();
    void selectDatabase();
    std::string readLine();
    std::string readBytes(std::size_t count);
    std::string readReply();
    void sendAll(const char *data, std::size_t size);
    void connectTcp();
    void connectUnix();
    void connectUnlocked();
    void closeUnlocked();
};

} // namespace detail
} // namespace m2energetic
