#include "concept_materializer.hpp"

#include "mysql_executor.hpp"

#include <algorithm>
#include <atomic>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>

namespace m2energetic {
namespace detail {
namespace {

bool isBindNameCharacter(unsigned char value)
{
    return (value >= 'a' && value <= 'z')
        || (value >= 'A' && value <= 'Z')
        || (value >= '0' && value <= '9')
        || value == '_' || value == '-' || value == '$' || value >= 0x80;
}

bool isQuote(char value)
{
    return value == '\'' || value == '"' || value == '`';
}

std::size_t quotedPartEnd(const std::string &value, std::size_t start)
{
    const char quote = value[start];
    for (std::size_t index = start + 1; index < value.size(); ++index) {
        if (value[index] != quote) {
            continue;
        }
        if (index + 1 < value.size() && value[index + 1] == quote) {
            ++index;
            continue;
        }
        return index + 1;
    }
    throw std::runtime_error("unterminated quote in concept SQL template");
}

void validateTablePrefix(const std::string &tablePrefix)
{
    for (unsigned char value : tablePrefix) {
        const bool isLowercase = value >= 'a' && value <= 'z';
        const bool isUppercase = value >= 'A' && value <= 'Z';
        const bool isDigit = value >= '0' && value <= '9';
        if (!isLowercase && !isUppercase && !isDigit && value != '_') {
            throw std::runtime_error("invalid Magento table prefix in concept query");
        }
    }
}

std::string replaceTablePrefix(const std::string &sqlTemplate, const std::string &tablePrefix)
{
    static const std::string token = "%[table_prefix]";
    std::string result;
    result.reserve(sqlTemplate.size() + tablePrefix.size());

    for (std::size_t index = 0; index < sqlTemplate.size();) {
        if (sqlTemplate[index] == '\'' || sqlTemplate[index] == '"') {
            const std::size_t end = quotedPartEnd(sqlTemplate, index);
            result.append(sqlTemplate, index, end - index);
            index = end;
            continue;
        }
        if (sqlTemplate[index] == '`') {
            result.push_back('`');
            ++index;
            bool closedIdentifier = false;
            while (index < sqlTemplate.size()) {
                if (sqlTemplate[index] == '`') {
                    result.push_back(sqlTemplate[index]);
                    ++index;
                    if (index < sqlTemplate.size() && sqlTemplate[index] == '`') {
                        result.push_back(sqlTemplate[index]);
                        ++index;
                        continue;
                    }
                    closedIdentifier = true;
                    break;
                }
                if (sqlTemplate.compare(index, token.size(), token) == 0) {
                    result += tablePrefix;
                    index += token.size();
                    continue;
                }
                result.push_back(sqlTemplate[index]);
                ++index;
            }
            if (!closedIdentifier) {
                throw std::runtime_error("unterminated identifier in concept SQL template");
            }
            continue;
        }
        if (sqlTemplate.compare(index, token.size(), token) == 0) {
            result += tablePrefix;
            index += token.size();
            continue;
        }
        result.push_back(sqlTemplate[index]);
        ++index;
    }

    return result;
}

const RuntimeInputValue *bindValue(
    const RuntimeInputMap &contextOverrides,
    const std::string &bindName)
{
    std::string inputName;
    if (bindName == "current_website_id") {
        inputName = "any.current_website_id";
    } else if (bindName == "current_store_id") {
        inputName = "any.current_store_id";
    } else if (bindName == "current_customer_id") {
        inputName = "any.current_customer_id";
    } else if (bindName == "current_product_id") {
        inputName = "any.entity_id.current_product";
    } else {
        return nullptr;
    }

    const auto value = contextOverrides.find(inputName);
    return value == contextOverrides.end() ? nullptr : &value->second;
}

std::optional<std::string> scalarBindValue(const RuntimeInputValue &value, const std::string &name)
{
    const auto scalar = std::get_if<std::optional<std::string>>(&value);
    if (scalar == nullptr) {
        throw std::runtime_error("concept bind variable " + name + " requires a scalar input");
    }
    return *scalar;
}

bool sameConcept(const CompiledConcept &left, const CompiledConcept &right)
{
    return left.tableName == right.tableName
        && left.columnName == right.columnName
        && left.sqlTemplate == right.sqlTemplate
        && left.bindVariables == right.bindVariables
        && left.resultType == right.resultType;
}

RuntimeInputValue conceptResult(const CompiledConcept &concept, const mysql::QueryResult &result)
{
    if (result.columns.empty()) {
        throw std::runtime_error("concept query returned no columns");
    }
    if (concept.resultType == "single") {
        if (result.rows.empty()) {
            return std::optional<std::string>();
        }
        if (result.rows.front().empty()) {
            throw std::runtime_error("concept query returned an invalid row");
        }
        return result.rows.front().front();
    }
    if (concept.resultType != "multiple") {
        throw std::runtime_error("unsupported concept result_type " + concept.resultType);
    }

    std::vector<std::optional<std::string>> values;
    values.reserve(result.rows.size());
    for (const auto &row : result.rows) {
        if (row.empty()) {
            throw std::runtime_error("concept query returned an invalid row");
        }
        values.push_back(row.front());
    }
    return values;
}

} // namespace

RenderedConceptQuery renderConceptQuery(
    const CompiledConcept &concept,
    const RuntimeInputMap &contextOverrides,
    const std::string &tablePrefix)
{
    validateTablePrefix(tablePrefix);
    const std::string sqlTemplate = replaceTablePrefix(concept.sqlTemplate, tablePrefix);
    const std::set<std::string> declaredBindVariables(
        concept.bindVariables.begin(),
        concept.bindVariables.end());
    if (declaredBindVariables.size() != concept.bindVariables.size()) {
        throw std::runtime_error("concept declares a bind variable more than once");
    }

    std::set<std::string> usedBindVariables;
    RenderedConceptQuery result;
    result.sql.reserve(sqlTemplate.size());
    for (std::size_t index = 0; index < sqlTemplate.size();) {
        if (isQuote(sqlTemplate[index])) {
            const std::size_t end = quotedPartEnd(sqlTemplate, index);
            result.sql.append(sqlTemplate, index, end - index);
            index = end;
            continue;
        }
        if (sqlTemplate[index] == ':'
            && index + 1 < sqlTemplate.size()
            && isBindNameCharacter(static_cast<unsigned char>(sqlTemplate[index + 1]))) {
            std::size_t end = index + 1;
            while (end < sqlTemplate.size()
                && isBindNameCharacter(static_cast<unsigned char>(sqlTemplate[end]))) {
                ++end;
            }
            const std::string name = sqlTemplate.substr(index + 1, end - index - 1);
            if (declaredBindVariables.find(name) == declaredBindVariables.end()) {
                throw std::runtime_error("concept bind variable " + name + " is not declared");
            }
            const RuntimeInputValue *value = bindValue(contextOverrides, name);
            if (value == nullptr) {
                throw std::runtime_error("missing value for concept bind variable " + name);
            }
            result.sql.push_back('?');
            result.bindValues.push_back(scalarBindValue(*value, name));
            usedBindVariables.insert(name);
            index = end;
            continue;
        }
        result.sql.push_back(sqlTemplate[index]);
        ++index;
    }

    for (const std::string &name : concept.bindVariables) {
        if (usedBindVariables.find(name) == usedBindVariables.end()) {
            throw std::runtime_error("declared concept bind variable " + name + " was not used");
        }
    }

    return result;
}

namespace {

using ExecutorFactory = std::function<mysql::MysqlExecutor *()>;
using ExecutorReleaser = std::function<void(mysql::MysqlExecutor *)>;

RuntimeInputMap materializeWithExecutorFactory(
    const CompiledSchedule &schedule,
    const RuntimeInputMap &contextOverrides,
    const std::string &tablePrefix,
    int concurrency,
    const ExecutorFactory &acquireExecutor,
    const ExecutorReleaser &releaseExecutor)
{
    if (concurrency < 1) {
        throw std::runtime_error("concept concurrency must be positive");
    }

    std::set<std::string> inputNames;
    for (const auto &input : schedule.inputs) {
        inputNames.insert(input.first);
    }

    std::map<std::string, CompiledConcept> usedConcepts;
    for (const CompiledConcept &concept : schedule.concepts) {
        const std::string inputName = concept.tableName + "." + concept.columnName;
        if (inputNames.find(inputName) == inputNames.end()) {
            continue;
        }
        const auto existing = usedConcepts.find(inputName);
        if (existing != usedConcepts.end()) {
            if (!sameConcept(existing->second, concept)) {
                throw std::runtime_error("conflicting concepts for input " + inputName);
            }
            continue;
        }
        usedConcepts.emplace(inputName, concept);
    }

    std::vector<std::pair<std::string, CompiledConcept>> tasks;
    tasks.reserve(usedConcepts.size());
    for (const auto &entry : usedConcepts) {
        if (contextOverrides.find(entry.first) == contextOverrides.end()) {
            tasks.push_back(entry);
        }
    }
    if (tasks.empty()) {
        return {};
    }

    std::vector<std::optional<RuntimeInputValue>> results(tasks.size());
    std::vector<std::exception_ptr> errors(tasks.size());
    std::atomic<std::size_t> nextTask(0);
    std::atomic<bool> cancelled(false);
    const std::size_t workerCount = std::min<std::size_t>(
        static_cast<std::size_t>(concurrency),
        tasks.size());
    std::vector<std::thread> workers;
    workers.reserve(workerCount);

    const auto runTasks = [&]() {
        mysql::MysqlExecutor *executor = acquireExecutor();
        while (true) {
            if (cancelled.load()) {
                break;
            }
            const std::size_t index = nextTask.fetch_add(1);
            if (index >= tasks.size()) {
                break;
            }
            if (cancelled.load()) {
                break;
            }
            try {
                const RenderedConceptQuery query = renderConceptQuery(
                    tasks[index].second,
                    contextOverrides,
                    tablePrefix);
                const mysql::QueryResult result = executor->execute(query.sql, query.bindValues);
                results[index] = conceptResult(tasks[index].second, result);
            } catch (const std::exception &exception) {
                errors[index] = std::make_exception_ptr(std::runtime_error(
                    "materialize concept for input " + tasks[index].first + ": " + exception.what()));
                cancelled.store(true);
            } catch (...) {
                errors[index] = std::current_exception();
                cancelled.store(true);
            }
        }
        releaseExecutor(executor);
    };

    try {
        for (std::size_t index = 0; index < workerCount; ++index) {
            workers.emplace_back(runTasks);
        }
    } catch (...) {
        for (std::thread &worker : workers) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        throw;
    }
    for (std::thread &worker : workers) {
        worker.join();
    }

    RuntimeInputMap materialized;
    for (std::size_t index = 0; index < tasks.size(); ++index) {
        if (errors[index] != nullptr) {
            std::rethrow_exception(errors[index]);
        }
    }
    for (std::size_t index = 0; index < tasks.size(); ++index) {
        if (!results[index].has_value()) {
            throw std::runtime_error("concept task returned no result for input " + tasks[index].first);
        }
        materialized.emplace(tasks[index].first, std::move(*results[index]));
    }
    return materialized;
}

} // namespace

RuntimeInputMap materializeConceptInputs(
    const CompiledSchedule &schedule,
    const RuntimeInputMap &contextOverrides,
    mysql::MysqlExecutorPool &pool,
    const std::string &tablePrefix,
    int concurrency)
{
    std::vector<std::shared_ptr<mysql::MysqlExecutor>> acquired;
    std::mutex acquiredMutex;
    return materializeWithExecutorFactory(
        schedule,
        contextOverrides,
        tablePrefix,
        concurrency,
        [&pool, &acquired, &acquiredMutex]() -> mysql::MysqlExecutor * {
            std::shared_ptr<mysql::MysqlExecutor> executor = pool.acquire();
            mysql::MysqlExecutor *raw = executor.get();
            std::lock_guard<std::mutex> lock(acquiredMutex);
            acquired.push_back(std::move(executor));
            return raw;
        },
        [&pool, &acquired, &acquiredMutex](mysql::MysqlExecutor *raw) {
            std::shared_ptr<mysql::MysqlExecutor> executor;
            {
                std::lock_guard<std::mutex> lock(acquiredMutex);
                for (auto it = acquired.begin(); it != acquired.end(); ++it) {
                    if (it->get() == raw) {
                        executor = *it;
                        acquired.erase(it);
                        break;
                    }
                }
            }
            pool.release(std::move(executor));
        });
}

RuntimeInputMap materializeConceptInputs(
    const CompiledSchedule &schedule,
    const RuntimeInputMap &contextOverrides,
    const std::string &mysqlConnection,
    const std::string &tablePrefix,
    int concurrency,
    std::chrono::seconds timeout)
{
    if (timeout <= std::chrono::seconds::zero()) {
        throw std::runtime_error("concept query timeout must be positive");
    }

    std::vector<std::unique_ptr<mysql::MysqlExecutor>> owned;
    std::mutex ownedMutex;
    return materializeWithExecutorFactory(
        schedule,
        contextOverrides,
        tablePrefix,
        concurrency,
        [&mysqlConnection, timeout, &owned, &ownedMutex]() -> mysql::MysqlExecutor * {
            std::unique_ptr<mysql::MysqlExecutor> executor =
                std::make_unique<mysql::MysqlExecutor>(mysqlConnection, timeout);
            mysql::MysqlExecutor *raw = executor.get();
            std::lock_guard<std::mutex> lock(ownedMutex);
            owned.push_back(std::move(executor));
            return raw;
        },
        [&owned, &ownedMutex](mysql::MysqlExecutor *raw) {
            std::lock_guard<std::mutex> lock(ownedMutex);
            for (auto it = owned.begin(); it != owned.end(); ++it) {
                if (it->get() == raw) {
                    owned.erase(it);
                    break;
                }
            }
        });
}

} // namespace detail
} // namespace m2energetic
