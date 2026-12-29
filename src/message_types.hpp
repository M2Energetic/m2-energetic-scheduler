#pragma once

#include "auto_products.hpp"
#include "yaml.hpp"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <string>

namespace m2energetic {
namespace detail {

struct ParsedMessage {
    std::string type;
    YamlNode values;
};

struct MessageHandlerContext {
    std::string magentoRoot;
    std::string remoteAddress;
    std::chrono::seconds timeout{120};
    bool logPrint = false;
};

using MessageHandlerFunction = std::function<std::string(const ParsedMessage &, const MessageHandlerContext &)>;

class MessageHandlerRegistry {
public:
    void registerHandler(const std::string &type, MessageHandlerFunction handler);
    bool hasHandler(const std::string &type) const;
    std::string handle(
        const ParsedMessage &message,
        const MessageHandlerContext &context) const;

private:
    std::map<std::string, MessageHandlerFunction> handlers;
};

ParsedMessage parseMessage(const std::string &rawPayload);
bool isTriggerMessageType(const std::string &type);
std::string requiredTransport(const std::string &type);
MessageHandlerRegistry &defaultMessageHandlerRegistry();
std::string handleMessage(
    const ParsedMessage &message,
    const std::string &magentoRoot,
    const std::string &remoteAddress,
    std::chrono::seconds timeout,
    bool logPrint = false);

} // namespace detail
} // namespace m2energetic
