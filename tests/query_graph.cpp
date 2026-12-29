#include "query_graph.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace m2energetic::detail;

void assertTrue(bool value, const std::string &message)
{
    if (!value) {
        throw std::runtime_error(message);
    }
}

CompiledQuery query(long index, const std::string &sql)
{
    CompiledQuery result;
    result.index = index;
    result.sqlTemplate = sql;
    result.resultType = "fetchAll";
    result.allColumns = {"id"};
    result.allTables = {"catalog_product_entity"};
    return result;
}

void addIteratorRowPlaceholder(CompiledQuery &source)
{
    Placeholder descriptor;
    descriptor.token = "%[iterator_row:depth:0 column:id]";
    descriptor.type = "iterator_row";
    descriptor.depth = 0;
    descriptor.column = "id";
    source.placeholders.push_back(descriptor);
}

void testQueriesWaitForParentsAndFanOutByDriverRows()
{
    CompiledSchedule schedule;
    schedule.queries.push_back(query(0, "SELECT 1 AS id"));

    CompiledQuery child = query(
        1,
        "SELECT %[iterator_row:depth:0 column:id] AS id");
    child.parentIndexes = {0};
    child.iteratorContextDriverIndexes = {0};
    addIteratorRowPlaceholder(child);
    schedule.queries.push_back(child);

    std::vector<std::string> executionOrder;
    std::mutex executionOrderMutex;
    std::atomic<int> currentlyExecuting{0};
    std::atomic<int> maximumExecuting{0};
    const QueryGraphResult result = executeQueryGraph(
        schedule,
        {},
        2,
        10,
        [](const RenderedScheduleQuery &rendered) {
            return std::to_string(rendered.index) + rendered.lineage;
        },
        [&](const RenderedScheduleQuery &rendered, std::size_t workerIndex) {
            static_cast<void>(workerIndex);
            const int active = currentlyExecuting.fetch_add(1) + 1;
            int observed = maximumExecuting.load();
            while (active > observed && !maximumExecuting.compare_exchange_weak(observed, active)) {
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            {
                std::lock_guard<std::mutex> lock(executionOrderMutex);
                executionOrder.push_back(std::to_string(rendered.index) + rendered.lineage);
            }
            currentlyExecuting.fetch_sub(1);
            if (rendered.index == 0) {
                return MainQueryRows{
                    {"id"},
                    {{std::optional<std::string>("parent-a")}, {std::optional<std::string>("parent-b")}},
                };
            }
            assertTrue(
                rendered.sql == "SELECT 'parent-a' AS id" || rendered.sql == "SELECT 'parent-b' AS id",
                "iterator row values must be rendered into child SQL");
            return MainQueryRows{{"id"}, {{std::optional<std::string>(rendered.sql)}}};
        });

    assertTrue(
        result.materializedQueries == 3,
        "driver rows must materialize one child per row; got " + std::to_string(result.materializedQueries));
    assertTrue(result.executedQueries == 3, "all successful runtime instances must execute");
    assertTrue(result.failedQueries == 0 && result.skippedQueries == 0, "successful dependencies must not be skipped");
    assertTrue(result.resultsByCacheId.size() == 3, "each distinct rendered query must be cached by its hash");
    assertTrue(executionOrder.size() == 3 && executionOrder.front() == "0", "children must wait for the driver result");
    assertTrue(maximumExecuting.load() <= 2, "query execution must respect the configured concurrency bound");
}

void testFailedParentSkipsDescendantsWithoutBlockingIndependentQueries()
{
    CompiledSchedule schedule;
    schedule.queries.push_back(query(0, "SELECT failure"));
    CompiledQuery child = query(1, "SELECT parent");
    child.parentIndexes = {0};
    schedule.queries.push_back(child);
    schedule.queries.push_back(query(2, "SELECT independent"));

    std::vector<long> executedIndexes;
    std::mutex executedIndexesMutex;
    const QueryGraphResult result = executeQueryGraph(
        schedule,
        {},
        2,
        10,
        [](const RenderedScheduleQuery &rendered) {
            return std::to_string(rendered.index);
        },
        [&](const RenderedScheduleQuery &rendered, std::size_t workerIndex) {
            static_cast<void>(workerIndex);
            {
                std::lock_guard<std::mutex> lock(executedIndexesMutex);
                executedIndexes.push_back(rendered.index);
            }
            if (rendered.index == 0) {
                throw std::runtime_error("expected SQL failure");
            }
            return MainQueryRows{{"id"}, {{std::optional<std::string>(std::to_string(rendered.index))}}};
        });

    assertTrue(result.failedQueries == 1, "a database error must be recorded on its query instance");
    assertTrue(result.skippedQueries == 1, "a failed parent must skip its dependent query");
    assertTrue(result.resultsByCacheId.size() == 1 && result.resultsByCacheId.count("2") == 1,
        "independent queries must complete and remain cacheable after another branch fails");
    assertTrue(executedIndexes.size() == 2, "a dependent query must not execute after its parent failed");
}

void testPreparedQueryExpandsListBindsOutsideQuotes()
{
    RenderedScheduleQuery query;
    query.sql = "SELECT :id AS id, note=':id' WHERE entity_id IN (:ids)";
    query.bindValues["id"] = SqlValue{SqlValue::Type::String, "42", {}};
    SqlValue ids;
    ids.type = SqlValue::Type::List;
    ids.values = {
        SqlValue{SqlValue::Type::String, "1", {}},
        SqlValue{SqlValue::Type::String, "2", {}},
    };
    query.bindValues["ids"] = ids;
    query.bindValues["unused"] = SqlValue{SqlValue::Type::String, "ignored", {}};

    const PreparedMainQuery prepared = prepareMainQuery(query);
    assertTrue(
        prepared.sql == "SELECT ? AS id, note=':id' WHERE entity_id IN (?, ?)",
        "named bind expansion must preserve quoted text and expand lists");
    assertTrue(prepared.bindValues.size() == 3, "only named binds present in SQL must be bound");
    assertTrue(prepared.bindValues[0] == std::optional<std::string>("42"), "scalar binds must preserve values");
    assertTrue(prepared.bindValues[1] == std::optional<std::string>("1"), "first list bind must preserve order");
    assertTrue(prepared.bindValues[2] == std::optional<std::string>("2"), "second list bind must preserve order");
}

void testRenderedQueryInlinesEscapedBindsOutsideQuotes()
{
    RenderedScheduleQuery query;
    query.sql = "SELECT :name AS name, note=':name' WHERE entity_id IN (:ids) AND flag=:flag AND missing=:missing";
    query.bindValues["name"] = SqlValue{SqlValue::Type::String, "O'Brien\\x", {}};
    SqlValue ids;
    ids.type = SqlValue::Type::List;
    ids.values = {
        SqlValue{SqlValue::Type::Number, "1", {}},
        SqlValue{SqlValue::Type::Number, "2", {}},
    };
    query.bindValues["ids"] = ids;
    query.bindValues["flag"] = SqlValue{SqlValue::Type::Boolean, "true", {}};
    query.bindValues["missing"] = SqlValue{SqlValue::Type::Null, "", {}};

    const std::string rendered = renderMainQuerySql(query);
    assertTrue(
        rendered
            == "SELECT 'O''Brien\\\\x' AS name, note=':name' WHERE entity_id IN (1, 2) "
               "AND flag=1 AND missing=NULL",
        "inline SQL must escape strings, keep quoted text and render lists like Go");
}

void testRenderedQueryRejectsMissingBind()
{
    RenderedScheduleQuery query;
    query.sql = "SELECT :absent";
    bool threw = false;
    try {
        renderMainQuerySql(query);
    } catch (const std::runtime_error &) {
        threw = true;
    }
    assertTrue(threw, "rendering a query with a missing named bind must fail");
}

void testSqlCacheIdPartsNormalizeSqlAndPhpStringBinds()
{
    RenderedScheduleQuery query;
    query.sql = "SELECT 'value' FROM t WHERE id=:id /* cache note */";
    query.bindValues["id"] = SqlValue{SqlValue::Type::String, "001", {}};

    const SqlCacheIdParts parts = buildSqlCacheIdParts(query);
    assertTrue(parts.cacheable, "ordinary SELECT statements must be cacheable");
    assertTrue(parts.normalizedSql == "selectvaluefromtwhereid=:id", "SQL cache text must follow the provider normalization");
    assertTrue(parts.bindEntries == std::vector<std::string>({"id: 1"}), "numeric strings must use PHP integer coercion");
}

void testNestedIteratorContextsResolveRowsFromAncestors()
{
    CompiledSchedule schedule;
    schedule.queries.push_back(query(0, "SELECT root"));

    CompiledQuery middle = query(
        1,
        "SELECT %[iterator_row:depth:0 column:id] AS id");
    middle.parentIndexes = {0};
    middle.iteratorContextDriverIndexes = {0};
    Placeholder middleRow;
    middleRow.token = "%[iterator_row:depth:0 column:id]";
    middleRow.type = "iterator_row";
    middleRow.depth = 0;
    middleRow.column = "id";
    middle.placeholders.push_back(middleRow);
    schedule.queries.push_back(middle);

    CompiledQuery leaf = query(
        2,
        "SELECT %[iterator_row:depth:0 column:id], "
        "%[iterator_row:depth:1 column:id], "
        "%[row:index:1 row:0 column:id]");
    leaf.parentIndexes = {0, 1};
    leaf.iteratorContextDriverIndexes = {0, 1};
    Placeholder outerRow;
    outerRow.token = "%[iterator_row:depth:0 column:id]";
    outerRow.type = "iterator_row";
    outerRow.depth = 0;
    outerRow.column = "id";
    Placeholder innerRow = outerRow;
    innerRow.token = "%[iterator_row:depth:1 column:id]";
    innerRow.depth = 1;
    Placeholder ancestorResult;
    ancestorResult.token = "%[row:index:1 row:0 column:id]";
    ancestorResult.type = "row";
    ancestorResult.index = 1;
    ancestorResult.row = 0;
    ancestorResult.column = "id";
    leaf.placeholders = {outerRow, innerRow, ancestorResult};
    schedule.queries.push_back(leaf);

    std::vector<std::string> leafSql;
    std::mutex leafSqlMutex;
    const QueryGraphResult result = executeQueryGraph(
        schedule,
        {},
        3,
        20,
        [](const RenderedScheduleQuery &rendered) {
            return std::to_string(rendered.index) + rendered.lineage;
        },
        [&](const RenderedScheduleQuery &rendered, std::size_t workerIndex) {
            static_cast<void>(workerIndex);
            if (rendered.index == 0) {
                return MainQueryRows{
                    {"id"},
                    {{std::optional<std::string>("outer-a")}, {std::optional<std::string>("outer-b")}},
                };
            }
            if (rendered.index == 1) {
                const std::string suffix = rendered.lineage == "/0:0" ? "a" : "b";
                return MainQueryRows{
                    {"id"},
                    {{std::optional<std::string>("inner-" + suffix + "-1")},
                        {std::optional<std::string>("inner-" + suffix + "-2")}},
                };
            }
            {
                std::lock_guard<std::mutex> lock(leafSqlMutex);
                leafSql.push_back(rendered.sql);
            }
            return MainQueryRows{{"value"}, {{std::optional<std::string>("ok")}}};
        });

    assertTrue(
        result.materializedQueries == 7,
        "nested iterator rows must materialize every descendant context; got "
            + std::to_string(result.materializedQueries));
    assertTrue(
        result.executedQueries == 7,
        "all nested runtime query instances must execute; got "
            + std::to_string(result.executedQueries));
    assertTrue(leafSql.size() == 4, "each nested branch must execute one leaf query");
    assertTrue(
        std::find(leafSql.begin(), leafSql.end(),
            "SELECT 'outer-a', 'inner-a-1', 'inner-a-1'") != leafSql.end(),
        "leaf placeholders must read outer, inner, and the ancestor query result from the correct branch");
}

void testSqlCacheIdPartsUseRuntimePhpBindStringification()
{
    RenderedScheduleQuery query;
    query.sql = "SELECT :fraction, :leading_zero";
    query.bindValues["fraction"] = SqlValue{
        SqlValue::Type::Number,
        "1.234567890123456",
        {},
    };
    query.bindValues["leading_zero"] = SqlValue{
        SqlValue::Type::String,
        "001",
        {},
    };

    const SqlCacheIdParts parts = buildSqlCacheIdParts(
        query,
        [](const SqlValue &value) {
            if (value.type == SqlValue::Type::Number) {
                return std::string("1.2345678901235");
            }
            return std::string("1");
        });

    assertTrue(
        parts.bindEntries == std::vector<std::string>({
            "fraction: 1.2345678901235",
            "leading_zero: 1",
        }),
        "cache bind entries must use the caller's PHP-compatible coercion");
}

void testIteratorExpansionHonorsMaterializedQueryLimit()
{
    CompiledSchedule schedule;
    schedule.queries.push_back(query(0, "SELECT root"));
    CompiledQuery child = query(1, "SELECT child");
    child.parentIndexes = {0};
    child.iteratorContextDriverIndexes = {0};
    schedule.queries.push_back(child);

    bool limitReached = false;
    try {
        executeQueryGraph(
            schedule,
            {},
            1,
            2,
            [](const RenderedScheduleQuery &rendered) {
                return std::to_string(rendered.index) + rendered.lineage;
            },
            [](const RenderedScheduleQuery &rendered, std::size_t) {
                if (rendered.index == 0) {
                    return MainQueryRows{
                        {"id"},
                        {{std::optional<std::string>("a")}, {std::optional<std::string>("b")}},
                    };
                }
                return MainQueryRows{{"id"}, {{std::optional<std::string>("child")}}};
            });
    } catch (const std::runtime_error &exception) {
        limitReached = std::string(exception.what()) == "maximum materialized query count exceeded";
    }

    assertTrue(limitReached, "iterator fan-out must stop before exceeding the configured query bound");
}

void testArrayScheduleInputsRenderAsSqlLists()
{
    CompiledSchedule schedule;
    MetadataValue values;
    values.name = "store.visibilities.2_and_4";
    values.type = "array";
    values.value = "array";
    values.arrayValues = {
        std::optional<std::string>("2"),
        std::optional<std::string>("4"),
    };
    schedule.inputs.emplace(values.name, values);

    CompiledQuery inputQuery = query(
        0,
        "SELECT 1 WHERE visibility IN (%[input_multiple:store.visibilities.2_and_4])");
    Placeholder input;
    input.token = "%[input_multiple:store.visibilities.2_and_4]";
    input.type = "input";
    input.name = "store.visibilities.2_and_4";
    inputQuery.placeholders.push_back(input);
    schedule.queries.push_back(inputQuery);

    std::string executedSql;
    const QueryGraphResult result = executeQueryGraph(
        schedule,
        {},
        1,
        10,
        [](const RenderedScheduleQuery &) { return "array-input-cache"; },
        [&](const RenderedScheduleQuery &rendered, std::size_t) {
            executedSql = rendered.sql;
            return MainQueryRows{};
        });

    assertTrue(result.executedQueries == 1 && result.skippedQueries == 0,
        "a supported schedule list input must not be skipped during rendering");
    assertTrue(executedSql == "SELECT 1 WHERE visibility IN ('2', '4')",
        "array input values must render as a comma-separated SQL value list");
}

void testAsyncQueryGraphReturnsBeforeWorkerCompletion()
{
    CompiledSchedule schedule;
    schedule.queries.push_back(query(0, "SELECT async"));
    RuntimeInputMap inputs;

    std::mutex mutex;
    std::condition_variable condition;
    bool workerStarted = false;
    bool releaseWorker = false;
    QueryGraphExecution execution(
        schedule,
        inputs,
        1,
        10,
        [](const RenderedScheduleQuery &) {
            return "async-cache-id";
        },
        [&](const RenderedScheduleQuery &, std::size_t) {
            std::unique_lock<std::mutex> lock(mutex);
            workerStarted = true;
            condition.notify_all();
            condition.wait(lock, [&]() {
                return releaseWorker;
            });
            return MainQueryRows{{"id"}, {{std::optional<std::string>("ready")}}};
        });

    execution.advance();
    {
        std::unique_lock<std::mutex> lock(mutex);
        condition.wait(lock, [&]() {
            return workerStarted;
        });
    }

    execution.advance();
    assertTrue(!execution.isFinished(), "non-blocking advance must leave an in-flight query unfinished");
    assertTrue(execution.result().resultsByCacheId.empty(), "unfinished results must not be exposed early");

    {
        std::lock_guard<std::mutex> lock(mutex);
        releaseWorker = true;
    }
    condition.notify_all();
    while (!execution.isFinished()) {
        execution.advance(true);
    }

    assertTrue(execution.result().resultsByCacheId.count("async-cache-id") == 1,
        "the completed native cache result must be available after coordinator advancement");
}

void testQueryGraphDestructionJoinsInFlightWorker()
{
    CompiledSchedule schedule;
    schedule.queries.push_back(query(0, "SELECT teardown"));
    RuntimeInputMap inputs;

    std::mutex mutex;
    std::condition_variable condition;
    bool workerStarted = false;
    bool releaseWorker = false;
    auto execution = std::make_unique<QueryGraphExecution>(
        schedule,
        inputs,
        1,
        10,
        [](const RenderedScheduleQuery &) {
            return "teardown-cache-id";
        },
        [&](const RenderedScheduleQuery &, std::size_t) {
            std::unique_lock<std::mutex> lock(mutex);
            workerStarted = true;
            condition.notify_all();
            condition.wait(lock, [&]() {
                return releaseWorker;
            });
            return MainQueryRows{};
        });

    execution->advance();
    {
        std::unique_lock<std::mutex> lock(mutex);
        condition.wait(lock, [&]() {
            return workerStarted;
        });
    }

    std::atomic<bool> destructorStarted(false);
    std::atomic<bool> destructionFinished(false);
    std::thread destroyer([
        execution = std::move(execution),
        &destructorStarted,
        &destructionFinished]() mutable {
        destructorStarted.store(true, std::memory_order_release);
        execution.reset();
        destructionFinished.store(true, std::memory_order_release);
    });
    while (!destructorStarted.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const bool waitedForWorker = !destructionFinished.load(std::memory_order_acquire);

    {
        std::lock_guard<std::mutex> lock(mutex);
        releaseWorker = true;
    }
    condition.notify_all();
    destroyer.join();

    assertTrue(waitedForWorker, "request-owned query graph destruction must join in-flight workers");
    assertTrue(destructionFinished.load(std::memory_order_acquire),
        "query graph destruction must finish after the worker is released");
}

void testQueryGraphCancellationAbortsActiveWorkersBeforeJoining()
{
    CompiledSchedule schedule;
    schedule.queries.push_back(query(0, "SELECT cancel"));
    RuntimeInputMap inputs;

    std::mutex mutex;
    std::condition_variable condition;
    bool workerStarted = false;
    bool releaseWorker = false;
    std::atomic<bool> abortCalled(false);
    auto execution = std::make_unique<QueryGraphExecution>(
        schedule,
        inputs,
        1,
        10,
        [](const RenderedScheduleQuery &) {
            return "cancel-cache-id";
        },
        [&](const RenderedScheduleQuery &, std::size_t) {
            std::unique_lock<std::mutex> lock(mutex);
            workerStarted = true;
            condition.notify_all();
            condition.wait(lock, [&]() {
                return releaseWorker || abortCalled.load(std::memory_order_acquire);
            });
            if (abortCalled.load(std::memory_order_acquire)) {
                throw std::runtime_error("MySQL client was aborted");
            }
            return MainQueryRows{};
        },
        [&](std::size_t workerIndex) {
            assertTrue(workerIndex == 0, "cancellation must target the active worker index");
            abortCalled.store(true, std::memory_order_release);
            {
                std::lock_guard<std::mutex> lock(mutex);
                releaseWorker = true;
            }
            condition.notify_all();
        });

    execution->advance();
    {
        std::unique_lock<std::mutex> lock(mutex);
        condition.wait(lock, [&]() {
            return workerStarted;
        });
    }

    execution->cancelQueuedTasks();
    execution.reset();

    assertTrue(abortCalled.load(std::memory_order_acquire),
        "cancellation must abort the active MySQL client before joining its worker");
}


void testEmptySuccessUnblocksDependantsAndKeepsDiagnosticState()
{
    CompiledSchedule schedule;
    schedule.queries.push_back(query(0, "SELECT empty"));
    CompiledQuery child = query(1, "SELECT dependent");
    child.parentIndexes = {0};
    schedule.queries.push_back(child);

    const QueryGraphResult result = executeQueryGraph(
        schedule,
        {},
        1,
        10,
        [](const RenderedScheduleQuery &rendered) {
            return std::to_string(rendered.index);
        },
        [](const RenderedScheduleQuery &rendered, std::size_t) {
            if (rendered.index == 0) {
                return MainQueryRows{};
            }
            return MainQueryRows{{"id"}, {{std::optional<std::string>("ok")}}};
        });

    assertTrue(result.failedQueries == 0 && result.skippedQueries == 1,
        "an empty successful parent must skip its dependants like the Go scheduler");
    assertTrue(result.executedQueries == 1,
        "dependants of an empty successful query must not execute");
    assertTrue(result.diagnostics.size() == 2, "both query instances must be diagnosed");
    bool foundEmpty = false;
    for (const QueryDiagnostic &diagnostic : result.diagnostics) {
        if (diagnostic.index == 0) {
            foundEmpty = diagnostic.state == "succeeded_empty";
        }
    }
    assertTrue(foundEmpty, "empty successful query diagnostics must use succeeded_empty state");
}

void testFailureRecordingMarksPendingInstances()
{
    CompiledSchedule schedule;
    schedule.queries.push_back(query(0, "SELECT first"));
    CompiledQuery child = query(1, "SELECT child");
    child.parentIndexes = {0};
    schedule.queries.push_back(child);

    std::mutex mutex;
    std::condition_variable condition;
    bool started = false;
    bool release = false;
    QueryGraphExecution execution(
        schedule,
        {},
        1,
        10,
        [](const RenderedScheduleQuery &rendered) {
            return std::to_string(rendered.index);
        },
        [&](const RenderedScheduleQuery &, std::size_t) {
            std::unique_lock<std::mutex> lock(mutex);
            started = true;
            condition.notify_all();
            condition.wait(lock, [&]() { return release; });
            return MainQueryRows{};
        });
    execution.advance();
    {
        std::unique_lock<std::mutex> lock(mutex);
        condition.wait(lock, [&]() { return started; });
    }
    execution.recordDiagnosticFailure("pipeline aborted");
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
    }
    condition.notify_all();
    execution.cancelQueuedTasks();

    const QueryGraphResult &result = execution.result();
    assertTrue(result.diagnostics.size() == 2,
        "failure diagnostics must cover every materialized query");
    bool foundChild = false;
    for (const QueryDiagnostic &diagnostic : result.diagnostics) {
        if (diagnostic.index == 1) {
            foundChild = diagnostic.state == "failed"
                && diagnostic.reason == "pipeline aborted";
        }
    }
    assertTrue(foundChild, "unfinished dependants must be recorded as failed with the pipeline error");
}

} // namespace

int main()
{
    try {
        testQueriesWaitForParentsAndFanOutByDriverRows();
        testFailedParentSkipsDescendantsWithoutBlockingIndependentQueries();
        testPreparedQueryExpandsListBindsOutsideQuotes();
        testRenderedQueryInlinesEscapedBindsOutsideQuotes();
        testRenderedQueryRejectsMissingBind();
        testSqlCacheIdPartsNormalizeSqlAndPhpStringBinds();
        testNestedIteratorContextsResolveRowsFromAncestors();
        testSqlCacheIdPartsUseRuntimePhpBindStringification();
        testIteratorExpansionHonorsMaterializedQueryLimit();
        testArrayScheduleInputsRenderAsSqlLists();
        testAsyncQueryGraphReturnsBeforeWorkerCompletion();
        testQueryGraphDestructionJoinsInFlightWorker();
        testQueryGraphCancellationAbortsActiveWorkersBeforeJoining();
        testEmptySuccessUnblocksDependantsAndKeepsDiagnosticState();
        testFailureRecordingMarksPendingInstances();
    } catch (const std::exception &exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }

    std::cout << "M2EnergeticScheduler query graph tests passed\n";
    return EXIT_SUCCESS;
}
