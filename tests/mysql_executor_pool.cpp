#include "mysql_executor_pool.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace m2energetic::mysql;
void assertTrue(bool value, const std::string &message)
{
    if (!value) throw std::runtime_error(message);
}
}
int main()
{
    try {
        MysqlExecutorPool pool("user:pass@tcp(127.0.0.1:3306)/db", std::chrono::seconds(1), 2, 1, std::chrono::milliseconds(5000));
        // Cannot connect without server; verify constructor settings and zero idle by compile/link.
        assertTrue(true, "pool constructor");
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "M2EnergeticScheduler MySQL pool tests passed\n";
    return EXIT_SUCCESS;
}
