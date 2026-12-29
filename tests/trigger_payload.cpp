#include "trigger_payload.hpp"
#include "json.hpp"

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace m2energetic::detail;
void assertTrue(bool value, const std::string &message)
{
    if (!value) throw std::runtime_error(message);
}
YamlNode basePayload()
{
    return parseJson(R"({
      "message_type":"trigger",
      "session_id":"session-1234567890",
      "schedule_type":"default",
      "mysql_connection":"u:p@tcp(127.0.0.1:3306)/magento",
      "table_prefix":"",
      "redis_connection":{"addr":"redis","port":6379,"password":"","database":0,"prefix":"m2nrgtc_"},
      "php_session_config":{"save_handler":"files","save_path":"/tmp"},
      "cache_hash_algorithm":"md5",
      "website_id":1,"website_code":"base","store_id":1,"store_code":"default",
      "full_action_name":"catalog_product_view",
      "is_cold_request":true,"is_tables_blacklist_enabled":false
    })");
}
void testRequiredFields()
{
    YamlNode base = basePayload();
    const TriggerPayload parsed = parseTriggerPayload(&base);
    assertTrue(parsed.sessionId == "session-1234567890", "session id");
    assertTrue(parsed.redisCachePrefix == "m2nrgtc_", "redis prefix");
    assertTrue(parsed.sessionConnection.has_value(), "session config");
}
void testRejectsMissingFields()
{
    YamlNode missing = basePayload();
    auto &mapping = missing.mapping;
    mapping.erase(std::remove_if(mapping.begin(), mapping.end(), [](const auto &entry) { return entry.first == "is_tables_blacklist_enabled"; }), mapping.end());
    bool failed = false;
    try { parseTriggerPayload(&missing); } catch (const std::exception &e) { failed = std::string(e.what()).find("is_tables_blacklist_enabled required") != std::string::npos; }
    assertTrue(failed, "missing blacklist flag must fail");
}

void testRedisAddressForms()
{
    YamlNode hostPort = basePayload();
    YamlNode *redis = hostPort.find("redis_connection");
    assertTrue(redis != nullptr, "redis connection exists");
    auto &mapping = redis->mapping;
    mapping.erase(std::remove_if(mapping.begin(), mapping.end(), [](const auto &entry) { return entry.first == "port"; }), mapping.end());
    for (auto &entry : mapping) {
        if (entry.first == "addr") entry.second.value = "redis:6380";
    }
    const TriggerPayload parsedHostPort = parseTriggerPayload(&hostPort);
    assertTrue(parsedHostPort.redisConnection.has_value(), "redis host:port parsed");
    assertTrue(parsedHostPort.redisConnection->network == "tcp", "redis host:port network");
    assertTrue(parsedHostPort.redisConnection->address == "redis", "redis host:port address");
    assertTrue(parsedHostPort.redisConnection->port == 6380, "redis host:port port");

    YamlNode unixPayload = basePayload();
    YamlNode *unixRedis = unixPayload.find("redis_connection");
    assertTrue(unixRedis != nullptr, "unix redis connection exists");
    auto &unixMapping = unixRedis->mapping;
    for (auto &entry : unixMapping) {
        if (entry.first == "addr") entry.second.value = "/run/redis.sock";
        if (entry.first == "port") entry.second.value = "0";
    }
    const TriggerPayload parsedUnix = parseTriggerPayload(&unixPayload);
    assertTrue(parsedUnix.redisConnection->network == "unix", "unix redis network");
    assertTrue(parsedUnix.redisConnection->address == "/run/redis.sock", "unix redis address");
    assertTrue(parsedUnix.redisConnection->port == 0, "unix redis port");
}

void testSessionRedisAddress()
{
    YamlNode payload = basePayload();
    YamlNode *session = payload.find("php_session_config");
    assertTrue(session != nullptr, "session config exists");
    session->mapping.clear();
    auto scalar = [](const std::string &name, const std::string &value) {
        YamlNode node;
        node.type = YamlNode::Type::Scalar;
        node.scalarKind = YamlNode::ScalarKind::String;
        node.value = value;
        return std::make_pair(name, std::move(node));
    };
    session->mapping.push_back(scalar("save_handler", "redis"));
    session->mapping.push_back(scalar("addr", "redis-session:6381"));
    { auto database = scalar("database", "2"); database.second.scalarKind = YamlNode::ScalarKind::Integer; session->mapping.push_back(std::move(database)); }
    const TriggerPayload parsed = parseTriggerPayload(&payload);
    assertTrue(parsed.sessionConnection.has_value(), "session redis connection exists");
    assertTrue(parsed.sessionConnection->address == "redis-session", "session redis host");
    assertTrue(parsed.sessionConnection->port == 6381, "session redis port");
    assertTrue(parsed.sessionConnection->database == 2, "session redis database");
}
}
int main(){try{testRequiredFields();testRejectsMissingFields();testRedisAddressForms();testSessionRedisAddress();}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return EXIT_FAILURE;}std::cout<<"M2EnergeticScheduler trigger payload tests passed\n";return EXIT_SUCCESS;}
