#include "mysql_executor.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void assertSame(const std::string &actual, const std::string &expected, const std::string &label)
{
    if (actual != expected) {
        throw std::runtime_error(label + " mismatch");
    }
}

void assertSame(unsigned int actual, unsigned int expected, const std::string &label)
{
    if (actual != expected) {
        throw std::runtime_error(label + " mismatch");
    }
}

void testMagentoConnectionString()
{
    const m2energetic::mysql::ConnectionDetails connection =
        m2energetic::mysql::MysqlExecutor::parseConnectionString(
            "energy_user:energy_password@tcp(db:3307)/magento");

    assertSame(connection.username, "energy_user", "username");
    assertSame(connection.password, "energy_password", "password");
    assertSame(connection.host, "db", "host");
    assertSame(connection.port, 3307, "port");
    assertSame(connection.database, "magento", "database");
}

void testDefaultPort()
{
    const m2energetic::mysql::ConnectionDetails connection =
        m2energetic::mysql::MysqlExecutor::parseConnectionString(
            "energy_user:energy_password@tcp(db)/magento");

    assertSame(connection.port, 3306, "default port");
}

void testInvalidConnectionString()
{
    try {
        m2energetic::mysql::MysqlExecutor::parseConnectionString(
            "energy_user:energy_password@tcp(db:invalid)/magento");
    } catch (const std::runtime_error &) {
        return;
    }

    throw std::runtime_error("invalid port should be rejected");
}

} // namespace

int main()
{
    try {
        testMagentoConnectionString();
        testDefaultPort();
        testInvalidConnectionString();
    } catch (const std::exception &exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }

    std::cout << "M2EnergeticScheduler MySQL connection string tests passed\n";
    return EXIT_SUCCESS;
}
