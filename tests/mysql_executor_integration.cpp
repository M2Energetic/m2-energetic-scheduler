#include "concept_materializer.hpp"
#include "mysql_executor.hpp"

#include <cstdlib>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

int main()
{
    const char *connectionString = std::getenv("M2ENERGETIC_TEST_MYSQL_CONNECTION");
    if (connectionString == nullptr || *connectionString == '\0') {
        std::cerr << "Set M2ENERGETIC_TEST_MYSQL_CONNECTION to a project MySQL DSN\n";
        return EXIT_FAILURE;
    }

    try {
        m2energetic::mysql::MysqlExecutor executor(
            connectionString,
            std::chrono::seconds(5));
        const m2energetic::mysql::QueryResult result = executor.execute(
            "SELECT ? AS bound_value, CAST(NULL AS CHAR) AS null_value",
            {std::optional<std::string>("42")});

        if (result.columns != std::vector<std::string>{"bound_value", "null_value"}) {
            throw std::runtime_error("MySQL result columns did not match the expected values");
        }
        if (result.rows.size() != 1 || result.rows.front().size() != 2) {
            throw std::runtime_error("MySQL query returned an unexpected number of rows or columns");
        }
        if (result.rows.front()[0] != std::optional<std::string>("42")) {
            throw std::runtime_error("MySQL prepared bind value did not round-trip");
        }
        if (result.rows.front()[1].has_value()) {
            throw std::runtime_error("MySQL NULL result was not preserved");
        }

        const m2energetic::mysql::QueryResult reusedConnectionResult = executor.execute(
            "SELECT ? AS reused_connection_value",
            {std::optional<std::string>("43")});
        if (reusedConnectionResult.rows.size() != 1
            || reusedConnectionResult.rows.front().size() != 1
            || reusedConnectionResult.rows.front().front() != std::optional<std::string>("43")) {
            throw std::runtime_error("MySQL connection did not execute a subsequent prepared query");
        }

        std::mutex mutex;
        std::condition_variable condition;
        bool queryStarted = false;
        std::string slowQueryError;
        std::thread slowQuery([
            &executor,
            &mutex,
            &condition,
            &queryStarted,
            &slowQueryError]() {
            {
                std::lock_guard<std::mutex> lock(mutex);
                queryStarted = true;
            }
            condition.notify_all();
            try {
                executor.execute("SELECT SLEEP(5)");
            } catch (const std::exception &exception) {
                std::lock_guard<std::mutex> lock(mutex);
                slowQueryError = exception.what();
                condition.notify_all();
            }
        });
        {
            std::unique_lock<std::mutex> lock(mutex);
            condition.wait(lock, [&]() {
                return queryStarted;
            });
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const auto abortStarted = std::chrono::steady_clock::now();
        executor.abortClient();
        slowQuery.join();
        const auto abortElapsed = std::chrono::steady_clock::now() - abortStarted;
        if (abortElapsed > std::chrono::seconds(2)) {
            throw std::runtime_error("MySQL client abort did not interrupt the blocked query promptly");
        }
        if (slowQueryError.empty()) {
            throw std::runtime_error("MySQL client abort did not make the blocked query fail");
        }

        m2energetic::detail::CompiledSchedule schedule;
        schedule.inputs.emplace(
            "any.bound_value",
            m2energetic::detail::MetadataValue{"any.bound_value", "string", ""});
        schedule.inputs.emplace(
            "any.values",
            m2energetic::detail::MetadataValue{"any.values", "array", ""});

        m2energetic::detail::CompiledConcept singleConcept;
        singleConcept.tableName = "any";
        singleConcept.columnName = "bound_value";
        singleConcept.sqlTemplate = "SELECT :current_store_id AS value";
        singleConcept.bindVariables = {"current_store_id"};
        singleConcept.resultType = "single";
        schedule.concepts.push_back(singleConcept);

        m2energetic::detail::CompiledConcept multipleConcept;
        multipleConcept.tableName = "any";
        multipleConcept.columnName = "values";
        multipleConcept.sqlTemplate = "SELECT 'first' AS value UNION ALL SELECT 'second' ORDER BY value";
        multipleConcept.resultType = "multiple";
        schedule.concepts.push_back(multipleConcept);

        m2energetic::detail::RuntimeInputMap contextOverrides;
        contextOverrides.emplace("any.current_store_id", std::optional<std::string>("42"));
        const m2energetic::detail::RuntimeInputMap materialized =
            m2energetic::detail::materializeConceptInputs(
                schedule,
                contextOverrides,
                connectionString,
                "",
                2,
                std::chrono::seconds(5));

        const auto singleValue = std::get_if<std::optional<std::string>>(
            &materialized.at("any.bound_value"));
        if (singleValue == nullptr || *singleValue != std::optional<std::string>("42")) {
            throw std::runtime_error("single concept result did not preserve the bound value");
        }

        const auto multipleValues = std::get_if<std::vector<std::optional<std::string>>>(
            &materialized.at("any.values"));
        if (multipleValues == nullptr
            || *multipleValues != std::vector<std::optional<std::string>>{
                std::optional<std::string>("first"),
                std::optional<std::string>("second")}) {
            throw std::runtime_error("multiple concept results did not preserve all row values");
        }
    } catch (const std::exception &exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }

    std::cout << "M2EnergeticScheduler MySQL integration test passed\n";
    return EXIT_SUCCESS;
}
