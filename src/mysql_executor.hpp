#pragma once

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace m2energetic {
namespace mysql {

struct QueryResult {
    std::vector<std::string> columns;
    std::vector<std::vector<std::optional<std::string>>> rows;
};

struct ConnectionDetails {
    std::string username;
    std::string password;
    std::string host;
    std::string database;
    unsigned int port = 3306;
};

class MysqlExecutor {
public:
    MysqlExecutor(std::string connectionString, std::chrono::seconds timeout);
    ~MysqlExecutor();

    MysqlExecutor(const MysqlExecutor &) = delete;
    MysqlExecutor &operator=(const MysqlExecutor &) = delete;

    static ConnectionDetails parseConnectionString(const std::string &connectionString);

    QueryResult execute(
        const std::string &sql,
        const std::vector<std::optional<std::string>> &bindValues = {}) const;

    // Executes a single text-protocol query (no server-side prepare), which
    // needs one round-trip instead of two. `renderedSql` must already contain
    // the SQL-escaped bind values.
    QueryResult executeRendered(const std::string &renderedSql) const;

    void abortClient() const;

private:
    struct Impl;
    Impl *impl;
};

} // namespace mysql
} // namespace m2energetic
