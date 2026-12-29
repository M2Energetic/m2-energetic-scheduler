#include "mysql_executor.hpp"

#ifdef M2ENERGETIC_MYSQL
#include <mysql.h>
#endif

#include <charconv>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <sys/socket.h>
#include <utility>

namespace m2energetic {
namespace mysql {

struct MysqlExecutor::Impl {
    std::string connectionString;
    std::chrono::seconds timeout;
    ConnectionDetails connectionDetails;
    std::mutex connectionMutex;
    std::mutex clientMutex;
    int clientSocket = -1;
    bool clientAborted = false;
#ifdef M2ENERGETIC_MYSQL
    MYSQL *connection = nullptr;
#endif

    Impl(std::string value, std::chrono::seconds valueTimeout)
        : connectionString(std::move(value))
        , timeout(valueTimeout)
        , connectionDetails(MysqlExecutor::parseConnectionString(connectionString))
    {
    }

#ifdef M2ENERGETIC_MYSQL
    // Locks connectionMutex for the whole query; callers keep it via the
    // returned unique_lock so the connection stays exclusive until completion.
    std::unique_lock<std::mutex> acquireConnection(MYSQL *&connection);
#endif
};

ConnectionDetails MysqlExecutor::parseConnectionString(const std::string &connectionString)
{
    const std::size_t protocolStart = connectionString.find("@tcp(");
    if (protocolStart == std::string::npos) {
        throw std::runtime_error("MySQL connection string must use @tcp(host:port)/database format");
    }

    const std::string credentials = connectionString.substr(0, protocolStart);
    const std::size_t passwordSeparator = credentials.find(':');
    if (passwordSeparator == std::string::npos || passwordSeparator == 0) {
        throw std::runtime_error("MySQL connection string must contain a username and password separator");
    }

    const std::size_t addressStart = protocolStart + 5;
    const std::size_t addressEnd = connectionString.find(')', addressStart);
    if (addressEnd == std::string::npos) {
        throw std::runtime_error("MySQL connection string has an unterminated TCP address");
    }

    const std::string address = connectionString.substr(addressStart, addressEnd - addressStart);
    if (address.empty()) {
        throw std::runtime_error("MySQL connection string host must not be empty");
    }

    ConnectionDetails result;
    result.username = credentials.substr(0, passwordSeparator);
    result.password = credentials.substr(passwordSeparator + 1);

    std::string portValue;
    if (address[0] == '[') {
        const std::size_t hostEnd = address.find(']');
        if (hostEnd == std::string::npos) {
            throw std::runtime_error("MySQL connection string has an invalid IPv6 host");
        }
        result.host = address.substr(1, hostEnd - 1);
        if (hostEnd + 1 < address.size()) {
            if (address[hostEnd + 1] != ':') {
                throw std::runtime_error("MySQL connection string has an invalid IPv6 port separator");
            }
            portValue = address.substr(hostEnd + 2);
        }
    } else {
        const std::size_t portSeparator = address.rfind(':');
        if (portSeparator == std::string::npos) {
            result.host = address;
        } else {
            result.host = address.substr(0, portSeparator);
            portValue = address.substr(portSeparator + 1);
        }
    }

    if (result.host.empty()) {
        throw std::runtime_error("MySQL connection string host must not be empty");
    }

    if (!portValue.empty()) {
        unsigned int port = 0;
        const char *begin = portValue.data();
        const char *end = begin + portValue.size();
        const auto parsed = std::from_chars(begin, end, port);
        if (parsed.ec != std::errc() || parsed.ptr != end || port == 0 || port > 65535) {
            throw std::runtime_error("MySQL connection string port must be between 1 and 65535");
        }
        result.port = port;
    } else if (address.back() == ':') {
        throw std::runtime_error("MySQL connection string port must not be empty");
    }

    if (connectionString.compare(addressEnd + 1, 1, "/") != 0) {
        throw std::runtime_error("MySQL connection string database path is required");
    }

    result.database = connectionString.substr(addressEnd + 2);
    if (result.database.empty()) {
        throw std::runtime_error("MySQL connection string database must not be empty");
    }

    const std::size_t optionsStart = result.database.find('?');
    if (optionsStart != std::string::npos) {
        result.database.resize(optionsStart);
    }
    if (result.database.empty()) {
        throw std::runtime_error("MySQL connection string database must not be empty");
    }

    return result;
}

#ifdef M2ENERGETIC_MYSQL
namespace {

std::string mysqlError(MYSQL *connection)
{
    const char *error = mysql_error(connection);
    return error == nullptr ? "unknown MySQL error" : error;
}

std::string mysqlStatementError(MYSQL_STMT *statement)
{
    const char *error = mysql_stmt_error(statement);
    return error == nullptr ? "unknown MySQL statement error" : error;
}

} // namespace

std::unique_lock<std::mutex> MysqlExecutor::Impl::acquireConnection(MYSQL *&result)
{
    std::unique_lock<std::mutex> lock(connectionMutex);
    {
        std::lock_guard<std::mutex> clientLock(clientMutex);
        if (clientAborted) {
            throw std::runtime_error("MySQL client was aborted");
        }
    }
    if (connection == nullptr) {
        MYSQL *created = mysql_init(nullptr);
        if (created == nullptr) {
            throw std::runtime_error("failed to initialize MySQL client");
        }

        const unsigned int timeoutSeconds = static_cast<unsigned int>(timeout.count());
        if (mysql_options(created, MYSQL_OPT_CONNECT_TIMEOUT, &timeoutSeconds) != 0
            || mysql_options(created, MYSQL_OPT_READ_TIMEOUT, &timeoutSeconds) != 0
            || mysql_options(created, MYSQL_OPT_WRITE_TIMEOUT, &timeoutSeconds) != 0) {
            const std::string error = mysqlError(created);
            mysql_close(created);
            throw std::runtime_error("failed to configure MySQL timeouts: " + error);
        }
        my_bool reconnect = 0;
        if (mysql_options(created, MYSQL_OPT_RECONNECT, &reconnect) != 0) {
            const std::string error = mysqlError(created);
            mysql_close(created);
            throw std::runtime_error("failed to disable MySQL automatic reconnect: " + error);
        }

        enum mysql_protocol_type protocol = MYSQL_PROTOCOL_TCP;
        if (mysql_options(created, MYSQL_OPT_PROTOCOL, &protocol) != 0) {
            const std::string error = mysqlError(created);
            mysql_close(created);
            throw std::runtime_error("failed to configure MySQL TCP protocol: " + error);
        }

        const char *charset = "utf8mb4";
        if (mysql_options(created, MYSQL_SET_CHARSET_NAME, charset) != 0) {
            const std::string error = mysqlError(created);
            mysql_close(created);
            throw std::runtime_error("failed to configure MySQL character set: " + error);
        }

        const ConnectionDetails &details = connectionDetails;
        if (!mysql_real_connect(
                created,
                details.host.c_str(),
                details.username.c_str(),
                details.password.c_str(),
                details.database.c_str(),
                details.port,
                nullptr,
                0)) {
            const std::string error = mysqlError(created);
            mysql_close(created);
            throw std::runtime_error("failed to connect to MySQL: " + error);
        }
        connection = created;
        {
            std::lock_guard<std::mutex> clientLock(clientMutex);
            clientSocket = mysql_get_socket(created);
            // The autorestart re-execs this process; without FD_CLOEXEC the
            // MySQL socket would be inherited and leak a server connection.
            if (clientSocket >= 0) {
                const int flags = fcntl(clientSocket, F_GETFD);
                if (flags < 0 || fcntl(clientSocket, F_SETFD, flags | FD_CLOEXEC) < 0) {
                    const std::string error = std::strerror(errno);
                    mysql_close(created);
                    connection = nullptr;
                    clientSocket = -1;
                    throw std::runtime_error("failed to set MySQL socket close-on-exec: " + error);
                }
            }
            if (clientAborted) {
                const int status = ::shutdown(clientSocket, SHUT_RDWR);
                if (status != 0 && errno != ENOTCONN && errno != EINVAL) {
                    const std::string error = std::strerror(errno);
                    mysql_close(created);
                    connection = nullptr;
                    clientSocket = -1;
                    throw std::runtime_error("failed to abort MySQL client socket: " + error);
                }
                throw std::runtime_error("MySQL client was aborted");
            }
        }
    }
    result = connection;
    return lock;
}
#endif

void MysqlExecutor::abortClient() const
{
    std::lock_guard<std::mutex> lock(impl->clientMutex);
    impl->clientAborted = true;
    const int socket = impl->clientSocket;
    if (socket >= 0) {
        const int status = ::shutdown(socket, SHUT_RDWR);
        if (status != 0 && errno != ENOTCONN && errno != EINVAL) {
            throw std::runtime_error(
                std::string("failed to abort MySQL client socket: ") + std::strerror(errno));
        }
    }
}

MysqlExecutor::MysqlExecutor(std::string connectionString, std::chrono::seconds timeout)
    : impl(new Impl(std::move(connectionString), timeout))
{
}

MysqlExecutor::~MysqlExecutor()
{
#ifdef M2ENERGETIC_MYSQL
    if (impl->connection != nullptr) {
        mysql_close(impl->connection);
    }
#endif
    delete impl;
}

QueryResult MysqlExecutor::execute(
    const std::string &sql,
    const std::vector<std::optional<std::string>> &bindValues) const
{
    if (impl->connectionString.empty()) {
        throw std::runtime_error("MySQL connection string is required");
    }
    if (sql.empty()) {
        throw std::runtime_error("MySQL query is required");
    }
    if (impl->timeout <= std::chrono::seconds::zero()) {
        throw std::runtime_error("MySQL query timeout must be positive");
    }
    if (impl->timeout.count() > std::numeric_limits<unsigned int>::max()) {
        throw std::runtime_error("MySQL query timeout is too large");
    }

#ifndef M2ENERGETIC_MYSQL
    static_cast<void>(bindValues);
    throw std::runtime_error("MySQL support was not enabled when this extension was built");
#else
    MYSQL *connection = nullptr;
    std::unique_lock<std::mutex> lock = impl->acquireConnection(connection);
    if (sql.size() > std::numeric_limits<unsigned long>::max()) {
        throw std::runtime_error("MySQL query is too large");
    }

    std::unique_ptr<MYSQL_STMT, decltype(&mysql_stmt_close)> statement(
        mysql_stmt_init(connection),
        &mysql_stmt_close);
    if (!statement) {
        throw std::runtime_error("failed to initialize MySQL statement: " + mysqlError(connection));
    }

    if (mysql_stmt_prepare(
            statement.get(),
            sql.c_str(),
            static_cast<unsigned long>(sql.size())) != 0) {
        throw std::runtime_error("failed to prepare MySQL query: " + mysqlStatementError(statement.get()));
    }
    if (mysql_stmt_param_count(statement.get()) != bindValues.size()) {
        throw std::runtime_error("MySQL query bind count does not match the supplied values");
    }

    std::vector<MYSQL_BIND> parameterBindings(bindValues.size(), MYSQL_BIND{});
    std::vector<unsigned long> parameterLengths(bindValues.size(), 0);
    std::vector<my_bool> parameterNulls(bindValues.size(), 0);
    for (std::size_t index = 0; index < bindValues.size(); ++index) {
        MYSQL_BIND &binding = parameterBindings[index];
        binding.buffer_type = MYSQL_TYPE_STRING;
        binding.is_null = &parameterNulls[index];
        binding.length = &parameterLengths[index];
        if (!bindValues[index].has_value()) {
            parameterNulls[index] = 1;
            continue;
        }
        if (bindValues[index]->size() > std::numeric_limits<unsigned long>::max()) {
            throw std::runtime_error("MySQL bind value is too large");
        }
        parameterLengths[index] = static_cast<unsigned long>(bindValues[index]->size());
        binding.buffer = const_cast<char *>(bindValues[index]->data());
        binding.buffer_length = parameterLengths[index];
    }
    if (!parameterBindings.empty()
        && mysql_stmt_bind_param(statement.get(), parameterBindings.data()) != 0) {
        throw std::runtime_error("failed to bind MySQL query values: " + mysqlStatementError(statement.get()));
    }

    my_bool updateMaxLength = 1;
    if (mysql_stmt_attr_set(statement.get(), STMT_ATTR_UPDATE_MAX_LENGTH, &updateMaxLength) != 0) {
        throw std::runtime_error("failed to configure MySQL result metadata: " + mysqlStatementError(statement.get()));
    }
    if (mysql_stmt_execute(statement.get()) != 0) {
        throw std::runtime_error("MySQL query failed: " + mysqlStatementError(statement.get()));
    }

    std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> metadata(
        mysql_stmt_result_metadata(statement.get()),
        &mysql_free_result);
    if (!metadata) {
        if (mysql_stmt_field_count(statement.get()) != 0) {
            throw std::runtime_error("failed to read MySQL result metadata: " + mysqlStatementError(statement.get()));
        }
        return {};
    }

    if (mysql_stmt_store_result(statement.get()) != 0) {
        throw std::runtime_error("failed to buffer MySQL query result: " + mysqlStatementError(statement.get()));
    }

    const unsigned int fieldCount = mysql_num_fields(metadata.get());
    MYSQL_FIELD *fields = mysql_fetch_fields(metadata.get());
    QueryResult queryResult;
    queryResult.columns.reserve(fieldCount);
    for (unsigned int index = 0; index < fieldCount; ++index) {
        queryResult.columns.emplace_back(fields[index].name == nullptr ? "" : fields[index].name);
    }

    std::vector<std::vector<char>> resultBuffers(fieldCount);
    std::vector<unsigned long> resultLengths(fieldCount, 0);
    std::vector<my_bool> resultNulls(fieldCount, 0);
    std::vector<my_bool> resultErrors(fieldCount, 0);
    std::vector<MYSQL_BIND> resultBindings(fieldCount, MYSQL_BIND{});
    for (unsigned int index = 0; index < fieldCount; ++index) {
        const unsigned long maxLength = fields[index].max_length;
        if (maxLength == std::numeric_limits<unsigned long>::max()) {
            throw std::runtime_error("MySQL result column is too large");
        }
        resultBuffers[index].resize(static_cast<std::size_t>(maxLength) + 1);
        MYSQL_BIND &binding = resultBindings[index];
        binding.buffer_type = MYSQL_TYPE_STRING;
        binding.buffer = resultBuffers[index].data();
        binding.buffer_length = static_cast<unsigned long>(resultBuffers[index].size());
        binding.length = &resultLengths[index];
        binding.is_null = &resultNulls[index];
        binding.error = &resultErrors[index];
    }
    if (fieldCount > 0 && mysql_stmt_bind_result(statement.get(), resultBindings.data()) != 0) {
        throw std::runtime_error("failed to bind MySQL result columns: " + mysqlStatementError(statement.get()));
    }

    while (true) {
        const int fetchStatus = mysql_stmt_fetch(statement.get());
        if (fetchStatus == MYSQL_NO_DATA) {
            break;
        }
        if (fetchStatus != 0 && fetchStatus != MYSQL_DATA_TRUNCATED) {
            throw std::runtime_error("failed to fetch MySQL result row: " + mysqlStatementError(statement.get()));
        }

        std::vector<std::optional<std::string>> values;
        values.reserve(fieldCount);
        for (unsigned int index = 0; index < fieldCount; ++index) {
            if (resultNulls[index] != 0) {
                values.emplace_back(std::nullopt);
                continue;
            }
            if (resultErrors[index] != 0) {
                if (resultLengths[index] > std::numeric_limits<unsigned long>::max() - 1) {
                    throw std::runtime_error("MySQL result column is too large");
                }
                std::vector<char> completeValue(static_cast<std::size_t>(resultLengths[index]) + 1);
                MYSQL_BIND columnBinding{};
                columnBinding.buffer_type = MYSQL_TYPE_STRING;
                columnBinding.buffer = completeValue.data();
                columnBinding.buffer_length = resultLengths[index];
                columnBinding.length = &resultLengths[index];
                columnBinding.is_null = &resultNulls[index];
                if (mysql_stmt_fetch_column(statement.get(), &columnBinding, index, 0) != 0) {
                    throw std::runtime_error("failed to read full MySQL result value: " + mysqlStatementError(statement.get()));
                }
                values.emplace_back(std::string(completeValue.data(), resultLengths[index]));
                continue;
            }
            values.emplace_back(std::string(resultBuffers[index].data(), resultLengths[index]));
        }
        queryResult.rows.push_back(std::move(values));
    }

    return queryResult;
#endif
}

QueryResult MysqlExecutor::executeRendered(const std::string &renderedSql) const
{
    if (impl->connectionString.empty()) {
        throw std::runtime_error("MySQL connection string is required");
    }
    if (renderedSql.empty()) {
        throw std::runtime_error("MySQL query is required");
    }
    if (impl->timeout <= std::chrono::seconds::zero()) {
        throw std::runtime_error("MySQL query timeout must be positive");
    }

#ifndef M2ENERGETIC_MYSQL
    throw std::runtime_error("MySQL support was not enabled when this extension was built");
#else
    MYSQL *connection = nullptr;
    std::unique_lock<std::mutex> lock = impl->acquireConnection(connection);

    if (mysql_real_query(
            connection,
            renderedSql.data(),
            static_cast<unsigned long>(renderedSql.size())) != 0) {
        throw std::runtime_error("MySQL query failed: " + mysqlError(connection));
    }

    std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> result(
        mysql_store_result(connection),
        &mysql_free_result);
    if (!result) {
        if (mysql_field_count(connection) != 0) {
            throw std::runtime_error("failed to buffer MySQL query result: " + mysqlError(connection));
        }
        return {};
    }

    const unsigned int fieldCount = mysql_num_fields(result.get());
    MYSQL_FIELD *fields = mysql_fetch_fields(result.get());
    QueryResult queryResult;
    queryResult.columns.reserve(fieldCount);
    for (unsigned int index = 0; index < fieldCount; ++index) {
        queryResult.columns.emplace_back(fields[index].name == nullptr ? "" : fields[index].name);
    }

    MYSQL_ROW row = nullptr;
    while ((row = mysql_fetch_row(result.get())) != nullptr) {
        const unsigned long *lengths = mysql_fetch_lengths(result.get());
        if (lengths == nullptr) {
            throw std::runtime_error("failed to read MySQL result lengths: " + mysqlError(connection));
        }
        std::vector<std::optional<std::string>> values;
        values.reserve(fieldCount);
        for (unsigned int index = 0; index < fieldCount; ++index) {
            if (row[index] == nullptr) {
                values.emplace_back(std::nullopt);
                continue;
            }
            values.emplace_back(std::string(row[index], lengths[index]));
        }
        queryResult.rows.push_back(std::move(values));
    }
    if (mysql_errno(connection) != 0) {
        throw std::runtime_error("failed to fetch MySQL result row: " + mysqlError(connection));
    }

    return queryResult;
#endif
}

} // namespace mysql
} // namespace m2energetic
