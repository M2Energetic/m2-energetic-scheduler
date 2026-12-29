#include "redis_client.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

namespace m2energetic {
namespace detail {
namespace {

void writeBulkString(std::string &buffer, const std::string &value)
{
    buffer += "$";
    buffer += std::to_string(value.size());
    buffer += "\r\n";
    buffer += value;
    buffer += "\r\n";
}

} // namespace

RedisClient::RedisClient(RedisClientOptions options)
    : options(std::move(options))
{
}

RedisClient::~RedisClient()
{
    close();
}

void RedisClient::connect()
{
    std::lock_guard<std::mutex> lock(mutex);
    connectUnlocked();
}

void RedisClient::close()
{
    std::lock_guard<std::mutex> lock(mutex);
    closeUnlocked();
}

void RedisClient::connectUnlocked()
{
    closeUnlocked();
    if (options.network == "unix") {
        connectUnix();
    } else {
        connectTcp();
    }
    authenticate();
    selectDatabase();
}

void RedisClient::closeUnlocked()
{
    if (socketFd >= 0) {
        ::close(socketFd);
        socketFd = -1;
    }
    readBuffer.clear();
    readOffset = 0;
}

void RedisClient::connectTcp()
{
    if (options.address.empty()) {
        throw std::runtime_error("Redis address must not be empty");
    }
    const std::string host = options.address;
    const std::string port = std::to_string(options.port <= 0 ? 6379 : options.port);
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo *result = nullptr;
    const int lookup = ::getaddrinfo(host.c_str(), port.c_str(), &hints, &result);
    if (lookup != 0) {
        throw std::runtime_error(
            "failed to resolve Redis host " + host + ": " + gai_strerror(lookup));
    }
    int connected = -1;
    for (addrinfo *entry = result; entry != nullptr; entry = entry->ai_next) {
        const int fd = ::socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
        if (fd < 0) {
            continue;
        }
        if (::connect(fd, entry->ai_addr, entry->ai_addrlen) == 0) {
            connected = fd;
            break;
        }
        ::close(fd);
    }
    ::freeaddrinfo(result);
    if (connected < 0) {
        throw std::runtime_error("could not connect to Redis at " + host + ":" + port);
    }
    // Autorestart re-execs this process; keep Redis sockets out of the child.
    const int flags = ::fcntl(connected, F_GETFD);
    if (flags >= 0) {
        ::fcntl(connected, F_SETFD, flags | FD_CLOEXEC);
    }
    socketFd = connected;
}

void RedisClient::connectUnix()
{
    if (options.address.empty()) {
        throw std::runtime_error("Redis Unix socket path must not be empty");
    }
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        throw std::runtime_error("could not create Redis Unix socket");
    }
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (options.address.size() >= sizeof(address.sun_path)) {
        ::close(fd);
        throw std::runtime_error("Redis Unix socket path is too long");
    }
    std::memcpy(address.sun_path, options.address.c_str(), options.address.size() + 1);
    if (::connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0) {
        const std::string error = std::strerror(errno);
        ::close(fd);
        throw std::runtime_error("could not connect to Redis Unix socket: " + error);
    }
    const int flags = ::fcntl(fd, F_GETFD);
    if (flags >= 0) {
        ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    }
    socketFd = fd;
}

void RedisClient::authenticate()
{
    if (options.password.empty()) {
        return;
    }
    const std::string command = "AUTH";
    const std::string arguments[] = {options.password};
    sendCommand(command, arguments, 1);
    const std::string response = readReply();
    if (response != "OK") {
        throw std::runtime_error("Redis authentication failed: " + response);
    }
}

void RedisClient::selectDatabase()
{
    if (options.database <= 0) {
        return;
    }
    const std::string command = "SELECT";
    const std::string arguments[] = {std::to_string(options.database)};
    sendCommand(command, arguments, 1);
    const std::string response = readReply();
    if (response != "OK") {
        throw std::runtime_error("Redis SELECT failed: " + response);
    }
}

void RedisClient::ensureConnected()
{
    if (socketFd < 0) {
        connectUnlocked();
    }
}

void RedisClient::sendAll(const char *data, std::size_t size)
{
    std::size_t offset = 0;
    while (offset < size) {
        const ssize_t sent = ::send(socketFd, data + offset, size - offset, MSG_NOSIGNAL);
        if (sent < 0) {
            if (errno == EINTR) {
                continue;
            }
            const std::string error = std::strerror(errno);
            closeUnlocked();
            throw std::runtime_error("failed to write Redis command: " + error);
        }
        if (sent == 0) {
            closeUnlocked();
            throw std::runtime_error("Redis connection closed while writing");
        }
        offset += static_cast<std::size_t>(sent);
    }
}

void RedisClient::sendCommand(const std::string &command, const std::string *arguments, std::size_t argumentCount)
{
    std::string buffer;
    buffer += "*";
    buffer += std::to_string(argumentCount + 1);
    buffer += "\r\n";
    writeBulkString(buffer, command);
    for (std::size_t index = 0; index < argumentCount; ++index) {
        writeBulkString(buffer, arguments[index]);
    }
    sendAll(buffer.data(), buffer.size());
}

std::string RedisClient::readBytes(std::size_t count)
{
    while (readBuffer.size() - readOffset < count) {
        char chunk[8192];
        const ssize_t received = ::recv(socketFd, chunk, sizeof(chunk), 0);
        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            const std::string error = std::strerror(errno);
            closeUnlocked();
            throw std::runtime_error("failed to read Redis reply: " + error);
        }
        if (received == 0) {
            closeUnlocked();
            throw std::runtime_error("Redis connection closed while reading");
        }
        if (readOffset > 0 && readOffset == readBuffer.size()) {
            readBuffer.clear();
            readOffset = 0;
        }
        readBuffer.append(chunk, static_cast<std::size_t>(received));
    }
    std::string result = readBuffer.substr(readOffset, count);
    readOffset += count;
    if (readOffset == readBuffer.size()) {
        readBuffer.clear();
        readOffset = 0;
    }
    return result;
}

std::string RedisClient::readLine()
{
    while (true) {
        const std::size_t newline = readBuffer.find("\r\n", readOffset);
        if (newline != std::string::npos) {
            std::string result = readBuffer.substr(readOffset, newline - readOffset);
            readOffset = newline + 2;
            if (readOffset == readBuffer.size()) {
                readBuffer.clear();
                readOffset = 0;
            }
            return result;
        }
        char chunk[8192];
        const ssize_t received = ::recv(socketFd, chunk, sizeof(chunk), 0);
        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            const std::string error = std::strerror(errno);
            closeUnlocked();
            throw std::runtime_error("failed to read Redis reply: " + error);
        }
        if (received == 0) {
            closeUnlocked();
            throw std::runtime_error("Redis connection closed while reading");
        }
        readBuffer.append(chunk, static_cast<std::size_t>(received));
    }
}

std::string RedisClient::readReply()
{
    const std::string header = readLine();
    if (header.empty()) {
        throw std::runtime_error("empty Redis reply");
    }
    const char type = header[0];
    const std::string payload = header.substr(1);
    switch (type) {
        case '+':
        case ':':
            return payload;
        case '-':
            throw std::runtime_error("Redis error: " + payload);
        case '$': {
            const long long length = std::stoll(payload);
            if (length < 0) {
                return std::string();
            }
            const std::string value = readBytes(static_cast<std::size_t>(length));
            readBytes(2);
            return value;
        }
        case '*': {
            const long long count = std::stoll(payload);
            if (count <= 0) {
                return std::string();
            }
            std::string result;
            for (long long index = 0; index < count; ++index) {
                const std::string element = readReply();
                if (!result.empty()) {
                    result.push_back('\n');
                }
                result += element;
            }
            return result;
        }
        default:
            throw std::runtime_error("unsupported Redis reply type");
    }
}

std::optional<std::string> RedisClient::get(const std::string &key)
{
    std::lock_guard<std::mutex> lock(mutex);
    ensureConnected();
    const std::string arguments[] = {key};
    sendCommand("GET", arguments, 1);
    const std::string header = readLine();
    if (header == "$-1") {
        return std::nullopt;
    }
    if (header.size() < 2 || header[0] != '$') {
        throw std::runtime_error("invalid Redis GET reply");
    }
    const long long length = std::stoll(header.substr(1));
    if (length < 0) {
        return std::nullopt;
    }
    const std::string value = readBytes(static_cast<std::size_t>(length));
    readBytes(2);
    return value;
}

std::optional<std::string> RedisClient::hget(const std::string &key, const std::string &field)
{
    std::lock_guard<std::mutex> lock(mutex);
    ensureConnected();
    const std::string arguments[] = {key, field};
    sendCommand("HGET", arguments, 2);
    const std::string header = readLine();
    if (header == "$-1") {
        return std::nullopt;
    }
    if (header.size() < 2 || header[0] != '$') {
        throw std::runtime_error("invalid Redis HGET reply");
    }
    const long long length = std::stoll(header.substr(1));
    if (length < 0) {
        return std::nullopt;
    }
    const std::string value = readBytes(static_cast<std::size_t>(length));
    readBytes(2);
    return value;
}

void RedisClient::set(const std::string &key, const std::string &value, long long ttlMilliseconds)
{
    std::lock_guard<std::mutex> lock(mutex);
    ensureConnected();
    if (ttlMilliseconds > 0) {
        const std::string arguments[] = {
            key,
            value,
            "PX",
            std::to_string(ttlMilliseconds),
        };
        sendCommand("SET", arguments, 4);
    } else {
        const std::string arguments[] = {key, value};
        sendCommand("SET", arguments, 2);
    }
    const std::string response = readReply();
    if (response != "OK") {
        throw std::runtime_error("Redis SET failed: " + response);
    }
}

} // namespace detail
} // namespace m2energetic
