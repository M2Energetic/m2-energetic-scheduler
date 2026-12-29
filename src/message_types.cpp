#include "message_types.hpp"

#include "json.hpp"
#include "text.hpp"

#include <stdexcept>

namespace m2energetic {
namespace detail {

ParsedMessage parseMessage(const std::string &rawPayload)
{
    const std::string trimmed = trim(rawPayload);
    if (trimmed.empty()) {
        throw std::runtime_error("payload required");
    }
    YamlNode root = parseJson(trimmed);
    if (root.type != YamlNode::Type::Mapping) {
        throw std::runtime_error("payload must be an object");
    }
    const YamlNode *messageType = root.find("message_type");
    if (messageType == nullptr) {
        throw std::runtime_error("message_type required in payload");
    }
    if (messageType->type != YamlNode::Type::Scalar
        || messageType->scalarKind != YamlNode::ScalarKind::String) {
        throw std::runtime_error("message_type must be a string");
    }
    ParsedMessage result;
    result.type = trim(messageType->value);
    for (auto &entry : root.mapping) {
        if (entry.first != "message_type") {
            result.values.mapping.push_back(entry);
        }
    }
    result.values.type = YamlNode::Type::Mapping;
    return result;
}

bool isTriggerMessageType(const std::string &type)
{
    return type == "trigger";
}

std::string requiredTransport(const std::string &type)
{
    return isTriggerMessageType(type) ? "UDP" : "TCP";
}

void MessageHandlerRegistry::registerHandler(const std::string &type, MessageHandlerFunction handler)
{
    if (type.empty() || !handler) {
        throw std::runtime_error("message handler registration requires a type and handler");
    }
    handlers[type] = std::move(handler);
}

bool MessageHandlerRegistry::hasHandler(const std::string &type) const
{
    return handlers.find(type) != handlers.end();
}

std::string MessageHandlerRegistry::handle(
    const ParsedMessage &message,
    const MessageHandlerContext &context) const
{
    const auto found = handlers.find(message.type);
    if (found == handlers.end()) {
        throw std::runtime_error(
            "Handler not registered for message type \"" + message.type
            + "\" from " + context.remoteAddress);
    }
    return found->second(message, context);
}

MessageHandlerRegistry &defaultMessageHandlerRegistry()
{
    static MessageHandlerRegistry registry = []() {
        MessageHandlerRegistry value;
        value.registerHandler(
            "auto_products_provider",
            [](const ParsedMessage &message, const MessageHandlerContext &context) {
                return encodeAutoProductsResponse(handleAutoProductsRequest(
                    message.values,
                    context.magentoRoot,
                    context.timeout,
                    context.remoteAddress));
            });
        return value;
    }();
    return registry;
}

std::string handleMessage(
    const ParsedMessage &message,
    const std::string &magentoRoot,
    const std::string &remoteAddress,
    std::chrono::seconds timeout,
    bool logPrint)
{
    return defaultMessageHandlerRegistry().handle(
        message,
        MessageHandlerContext{magentoRoot, remoteAddress, timeout, logPrint});
}

} // namespace detail
} // namespace m2energetic
