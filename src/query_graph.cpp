#include "query_graph.hpp"

#include "cache.hpp"
#include "log.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <queue>
#include <regex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <utility>

namespace m2energetic {
namespace detail {
namespace {

using RuntimeRow = std::map<std::string, std::optional<std::string>>;

struct IteratorFrame {
    long driverIndex = 0;
    std::size_t rowOrdinal = 0;
    RuntimeRow row;
};

struct QueryContext {
    std::vector<IteratorFrame> frames;
    std::string lineage;

    std::vector<long> rowOrdinals() const
    {
        std::vector<long> result;
        result.reserve(frames.size());
        for (const IteratorFrame &frame : frames) {
            result.push_back(static_cast<long>(frame.rowOrdinal));
        }
        return result;
    }
};

struct ContextPlan {
    std::vector<const CompiledQuery *> queries;
    std::map<long, std::unique_ptr<ContextPlan>> children;
};

enum class InstanceState {
    Pending,
    Ready,
    InFlight,
    Succeeded,
    SucceededEmpty,
    Failed,
    SkippedDependency,
    SkippedRender,
};

struct QueryInstance {
    const CompiledQuery *query = nullptr;
    std::shared_ptr<QueryContext> context;
    std::string key;
    std::string cacheId;
    RenderedScheduleQuery rendered;
    InstanceState state = InstanceState::Pending;
    bool wasExecuted = false;
    double queryTimeSec = 0;
    std::string reason;
    bool diagnosticRecorded = false;
    std::vector<QueryInstance *> parents;
    std::vector<QueryInstance *> dependants;
    std::vector<QueryInstance *> outputs;
    std::vector<RuntimeRow> rows;
};

std::string queryCacheProjectionKey(const CachedSqlResult &result);

struct ActivationCursor {
    QueryInstance *driver = nullptr;
    const ContextPlan *plan = nullptr;
    std::size_t row = 0;
};

struct QueryTask {
    std::string instanceKey;
    RenderedScheduleQuery query;
};

struct QueryCompletion {
    std::string instanceKey;
    MainQueryRows rows;
    std::string error;
    double queryTimeSec = 0;
};

struct WorkerState {
    std::mutex mutex;
    std::condition_variable tasksAvailable;
    std::condition_variable completionsAvailable;
    std::deque<QueryTask> tasks;
    std::deque<QueryCompletion> completions;
    std::vector<std::size_t> activeWorkers;
    bool stopping = false;
};

class QueryWorkers {
public:
    QueryWorkers(
        std::size_t count,
        QueryExecutionFunction execute,
        QueryAbortFunction abort)
        : state(std::make_shared<WorkerState>())
        , execution(std::make_shared<QueryExecutionFunction>(std::move(execute)))
        , abort(std::move(abort))
    {
        if (!*execution) {
            throw std::runtime_error("query execution callback is required");
        }
        threads.reserve(count);
        for (std::size_t workerIndex = 0; workerIndex < count; ++workerIndex) {
            threads.emplace_back([state = this->state, execution = this->execution, workerIndex]() {
                while (true) {
                    QueryTask task;
                    {
                        std::unique_lock<std::mutex> lock(state->mutex);
                        state->tasksAvailable.wait(lock, [&]() {
                            return state->stopping || !state->tasks.empty();
                        });
                        if (state->stopping && state->tasks.empty()) {
                            return;
                        }
                        task = std::move(state->tasks.front());
                        state->tasks.pop_front();
                        state->activeWorkers.push_back(workerIndex);
                    }

                    QueryCompletion completion;
                    completion.instanceKey = std::move(task.instanceKey);
                    const auto started = std::chrono::steady_clock::now();
                    try {
                        completion.rows = (*execution)(task.query, workerIndex);
                    } catch (const std::exception &exception) {
                        completion.error = exception.what();
                    } catch (...) {
                        completion.error = "query execution failed with an unknown error";
                    }
                    completion.queryTimeSec = std::chrono::duration<double>(
                        std::chrono::steady_clock::now() - started).count();
                    {
                        std::lock_guard<std::mutex> lock(state->mutex);
                        state->activeWorkers.erase(
                            std::remove(
                                state->activeWorkers.begin(),
                                state->activeWorkers.end(),
                                workerIndex),
                            state->activeWorkers.end());
                        state->completions.push_back(std::move(completion));
                    }
                    state->completionsAvailable.notify_one();
                }
            });
        }
    }

    ~QueryWorkers()
    {
        cancelQueuedTasks();
        join();
    }

    void submit(QueryTask task)
    {
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (state->stopping) {
                throw std::runtime_error("query worker pool is stopping");
            }
            state->tasks.push_back(std::move(task));
        }
        state->tasksAvailable.notify_one();
    }

    QueryCompletion take()
    {
        std::unique_lock<std::mutex> lock(state->mutex);
        state->completionsAvailable.wait(lock, [&]() {
            return state->stopping || !state->completions.empty();
        });
        if (state->completions.empty()) {
            throw std::runtime_error("query worker pool stopped before completing work");
        }
        QueryCompletion result = std::move(state->completions.front());
        state->completions.pop_front();
        return result;
    }

    bool tryTake(QueryCompletion &result)
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->completions.empty()) {
            return false;
        }
        result = std::move(state->completions.front());
        state->completions.pop_front();
        return true;
    }

    bool waitForCompletion(std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(state->mutex);
        if (!state->completions.empty() || state->stopping) {
            return !state->completions.empty();
        }
        state->completionsAvailable.wait_for(lock, timeout, [&]() {
            return state->stopping || !state->completions.empty();
        });
        return !state->completions.empty();
    }

    void cancelQueuedTasks()
    {
        std::vector<std::size_t> active;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->stopping = true;
            state->tasks.clear();
            active = state->activeWorkers;
        }
        state->tasksAvailable.notify_all();
        state->completionsAvailable.notify_all();
        if (abort) {
            for (std::size_t workerIndex : active) {
                try {
                    abort(workerIndex);
                } catch (...) {
                }
            }
        }
    }

    void join()
    {
        for (std::thread &thread : threads) {
            if (thread.joinable()) {
                thread.join();
            }
        }
        threads.clear();
    }

private:
    std::shared_ptr<WorkerState> state;
    std::shared_ptr<QueryExecutionFunction> execution;
    QueryAbortFunction abort;
    std::vector<std::thread> threads;
};

SqlValue nullValue()
{
    SqlValue result;
    result.type = SqlValue::Type::Null;
    return result;
}

SqlValue stringValue(const std::string &value)
{
    SqlValue result;
    result.type = SqlValue::Type::String;
    result.scalar = value;
    return result;
}

SqlValue inputValue(const RuntimeInputValue &value)
{
    if (const auto *scalar = std::get_if<std::optional<std::string>>(&value)) {
        return scalar->has_value() ? stringValue(**scalar) : nullValue();
    }
    SqlValue result;
    result.type = SqlValue::Type::List;
    const auto &items = std::get<std::vector<std::optional<std::string>>>(value);
    result.values.reserve(items.size());
    for (const auto &item : items) {
        result.values.push_back(item.has_value() ? stringValue(*item) : nullValue());
    }
    return result;
}

SqlValue metadataValue(const MetadataValue &value)
{
    if (value.type == "null") {
        return nullValue();
    }
    if (value.type == "bool") {
        return SqlValue{SqlValue::Type::Boolean, value.value == "true" ? "1" : "0", {}};
    }
    if (value.type == "integer" || value.type == "float") {
        return SqlValue{SqlValue::Type::Number, value.value, value.type == "float", {}};
    }
    if (value.type == "array") {
        SqlValue result;
        result.type = SqlValue::Type::List;
        result.values.reserve(value.arrayValues.size());
        for (const auto &item : value.arrayValues) {
            result.values.push_back(item.has_value() ? stringValue(*item) : nullValue());
        }
        return result;
    }
    return stringValue(value.value);
}

SqlValue constantValue(const CompiledBind &bind)
{
    if (bind.constantType == "null") {
        return nullValue();
    }
    if (bind.constantType == "bool") {
        return SqlValue{SqlValue::Type::Boolean, bind.constantValue == "true" ? "1" : "0", {}};
    }
    if (bind.constantType == "integer" || bind.constantType == "float") {
        return SqlValue{SqlValue::Type::Number, bind.constantValue, bind.constantType == "float", {}};
    }
    return stringValue(bind.constantValue);
}

std::optional<SqlValue> findRuntimeValue(
    const RuntimeInputMap &overrides,
    const CompiledSchedule &schedule,
    const std::string &name)
{
    const auto override = overrides.find(name);
    if (override != overrides.end()) {
        return inputValue(override->second);
    }
    const auto input = schedule.inputs.find(name);
    if (input == schedule.inputs.end()) {
        return std::nullopt;
    }
    return metadataValue(input->second);
}

std::string sqlValueText(const SqlValue &value)
{
    switch (value.type) {
        case SqlValue::Type::Null:
            return "<nil>";
        case SqlValue::Type::Boolean:
        case SqlValue::Type::Number:
        case SqlValue::Type::String:
            return value.scalar;
        case SqlValue::Type::List: {
            std::string result;
            for (std::size_t index = 0; index < value.values.size(); ++index) {
                if (index != 0) {
                    result.push_back(' ');
                }
                result += sqlValueText(value.values[index]);
            }
            return result;
        }
    }
    return {};
}

std::string escapeSqlText(const std::string &value, char quote)
{
    std::string result;
    result.reserve(value.size());
    for (char character : value) {
        switch (character) {
            case '\\': result += "\\\\"; break;
            case '\0': result += "\\0"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\x1a': result += "\\Z"; break;
            default:
                result.push_back(character);
                if (character == quote) {
                    result.push_back(character);
                }
                break;
        }
    }
    return result;
}

std::string renderSqlValue(const SqlValue &value, bool raw = false)
{
    switch (value.type) {
        case SqlValue::Type::Null:
            return raw ? "" : "NULL";
        case SqlValue::Type::Boolean:
            if (raw) {
                return value.scalar == "1" ? "true" : "false";
            }
            return value.scalar == "1" ? "1" : "0";
        case SqlValue::Type::Number:
            return value.scalar;
        case SqlValue::Type::String:
            return raw ? value.scalar : "'" + escapeSqlText(value.scalar, '\'') + "'";
        case SqlValue::Type::List: {
            if (value.values.empty()) {
                throw std::runtime_error("empty SQL value list");
            }
            std::string result;
            for (std::size_t index = 0; index < value.values.size(); ++index) {
                if (index != 0) {
                    result += ", ";
                }
                result += renderSqlValue(value.values[index], raw);
            }
            return result;
        }
    }
    throw std::runtime_error("unsupported SQL value type");
}

std::string renderQuotedValue(const SqlValue &value, char quote, bool raw)
{
    if (value.type == SqlValue::Type::List) {
        if (!raw) {
            throw std::runtime_error("list placeholder cannot be embedded in quoted text");
        }
        return renderSqlValue(value, true);
    }
    const std::string text = sqlValueText(value);
    return raw ? text : escapeSqlText(text, quote);
}

std::string basePlaceholderToken(const std::string &token)
{
    const std::string rawSuffix = "|raw]";
    if (token.size() >= rawSuffix.size()
        && token.compare(token.size() - rawSuffix.size(), rawSuffix.size(), rawSuffix) == 0) {
        return token.substr(0, token.size() - rawSuffix.size()) + "]";
    }
    return token;
}

std::size_t quotedEnd(const std::string &sql, std::size_t start)
{
    const char quote = sql[start];
    for (std::size_t position = start + 1; position < sql.size(); ++position) {
        if (quote != '`' && sql[position] == '\\' && position + 1 < sql.size()) {
            ++position;
            continue;
        }
        if (sql[position] == quote) {
            if (position + 1 < sql.size() && sql[position + 1] == quote) {
                ++position;
                continue;
            }
            return position;
        }
    }
    return sql.size();
}

bool startsLineComment(const std::string &sql, std::size_t position)
{
    if (sql[position] == '#') {
        return true;
    }
    return sql.compare(position, 2, "--") == 0
        && (position + 2 == sql.size()
            || static_cast<unsigned char>(sql[position + 2]) <= static_cast<unsigned char>(' '));
}

std::size_t lineCommentEnd(const std::string &sql, std::size_t position)
{
    const std::size_t end = sql.find_first_of("\r\n", position);
    return end == std::string::npos ? sql.size() : end;
}

std::string stripSqlComments(const std::string &sql)
{
    std::string result;
    result.reserve(sql.size());
    std::size_t position = 0;
    while (position < sql.size()) {
        const char current = sql[position];
        if (current == '\'' || current == '"' || current == '`') {
            const std::size_t end = quotedEnd(sql, position);
            const std::size_t exclusive = end >= sql.size() ? sql.size() : end + 1;
            result.append(sql, position, exclusive - position);
            position = exclusive;
            continue;
        }
        if (startsLineComment(sql, position)) {
            position = lineCommentEnd(sql, position);
            continue;
        }
        if (sql.compare(position, 2, "/*") == 0) {
            const std::size_t close = sql.find("*/", position + 2);
            position = close == std::string::npos ? sql.size() : close + 2;
            result.push_back(' ');
            continue;
        }
        result.push_back(current);
        ++position;
    }
    return result;
}

std::string lowerAscii(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

const Placeholder *findPlaceholder(const CompiledQuery &query, const std::string &token)
{
    const std::string base = basePlaceholderToken(token);
    for (const Placeholder &placeholder : query.placeholders) {
        if (basePlaceholderToken(placeholder.token) == base) {
            return &placeholder;
        }
    }
    return nullptr;
}

std::string contextLineage(const std::vector<IteratorFrame> &frames, std::size_t depth)
{
    std::string result;
    for (std::size_t index = 0; index < depth; ++index) {
        result += "/" + std::to_string(frames[index].driverIndex)
            + ":" + std::to_string(frames[index].rowOrdinal);
    }
    return result;
}

std::string instanceKey(long index, const std::string &lineage)
{
    return std::to_string(index) + "@" + lineage;
}

RuntimeRow makeRow(
    const std::vector<std::string> &columns,
    const std::vector<std::optional<std::string>> &values)
{
    RuntimeRow result;
    const std::size_t count = std::min(columns.size(), values.size());
    for (std::size_t index = 0; index < count; ++index) {
        result.emplace(columns[index], values[index]);
    }
    return result;
}

const RuntimeRow *rowAt(const QueryContext &context, long depth)
{
    if (depth < 0 || static_cast<std::size_t>(depth) >= context.frames.size()) {
        return nullptr;
    }
    return &context.frames[static_cast<std::size_t>(depth)].row;
}

std::string exactQueryIdentity(const RenderedScheduleQuery &query)
{
    std::string key;
    auto writePart = [&key](const std::string &value) {
        key += std::to_string(value.size());
        key.push_back(':');
        key += value;
    };
    writePart(query.sql);
    for (const auto &entry : query.bindValues) {
        writePart(entry.first);
        if (entry.second.type == SqlValue::Type::List) {
            for (const SqlValue &item : entry.second.values) {
                writePart(item.scalar);
            }
        } else {
            writePart(entry.second.scalar);
        }
    }
    return key;
}

struct GraphRuntime {
    const CompiledSchedule &schedule;
    const RuntimeInputMap &overrides;
    const QueryCacheIdFunction &cacheId;
    QueryGraphResult result;
    std::map<long, const CompiledQuery *> templates;
    std::map<std::string, std::unique_ptr<QueryInstance>> instances;
    std::map<std::string, std::string> reusableByExactQuery;
    std::map<std::string, std::vector<QueryInstance *>> inflightByExactQuery;
    std::vector<std::unique_ptr<CompiledQuery>> auxiliaryTemplates;
    std::map<long, AuxiliaryResultProcessor> auxiliaryProcessors;
    std::vector<QueryInstance *> preparedOutputs;
    long lastAuxiliaryIndex = -1;
    std::deque<QueryInstance *> ready;
    std::deque<ActivationCursor> activations;
    std::unique_ptr<ContextPlan> rootPlan = std::make_unique<ContextPlan>();
    std::size_t pending = 0;
    std::size_t maxMaterializedQueries = 0;
    bool collectDiagnostics = true;
    std::vector<std::string> newlyCachedIds;

    GraphRuntime(
        const CompiledSchedule &valueSchedule,
        const RuntimeInputMap &valueOverrides,
        const QueryCacheIdFunction &valueCacheId,
        int maxQueries,
        long baseLastQueryIndex = -1)
        : schedule(valueSchedule)
        , overrides(valueOverrides)
        , cacheId(valueCacheId)
        , maxMaterializedQueries(static_cast<std::size_t>(maxQueries))
        , lastAuxiliaryIndex(baseLastQueryIndex)
    {
        for (const CompiledQuery &query : schedule.queries) {
            lastAuxiliaryIndex = std::max(lastAuxiliaryIndex, query.index);
        }
    }

    const CompiledQuery *findTemplate(long index) const
    {
        const auto found = templates.find(index);
        return found == templates.end() ? nullptr : found->second;
    }

    ContextPlan *planForPath(const std::vector<long> &path)
    {
        ContextPlan *plan = rootPlan.get();
        for (long driver : path) {
            const auto child = plan->children.find(driver);
            if (child == plan->children.end()) {
                return nullptr;
            }
            plan = child->second.get();
        }
        return plan;
    }

    void buildPlan()
    {
        for (const CompiledQuery &query : schedule.queries) {
            if (!templates.emplace(query.index, &query).second) {
                throw std::runtime_error("duplicate schedule query index " + std::to_string(query.index));
            }
        }
        if (schedule.queries.empty()) {
            rootPlan.reset();
            return;
        }
        for (const CompiledQuery &query : schedule.queries) {
            ContextPlan *plan = rootPlan.get();
            for (long driver : query.iteratorContextDriverIndexes) {
                auto &child = plan->children[driver];
                if (!child) {
                    child = std::make_unique<ContextPlan>();
                }
                plan = child.get();
            }
            plan->queries.push_back(&query);
        }
        std::vector<long> rootPath;
        sortContextPlan(*rootPlan, rootPath);
        std::vector<const ContextPlan *> plans{rootPlan.get()};
        while (!plans.empty()) {
            const ContextPlan *plan = plans.back();
            plans.pop_back();
            for (std::size_t position = 0; position < plan->queries.size(); ++position) {
                result.templatePositions.emplace(plan->queries[position]->index, position);
            }
            for (const auto &child : plan->children) {
                plans.push_back(child.second.get());
            }
        }
    }

    void sortContextPlan(ContextPlan &plan, const std::vector<long> &path)
    {
        std::map<long, const CompiledQuery *> local;
        for (const CompiledQuery *query : plan.queries) {
            local.emplace(query->index, query);
        }
        std::map<long, std::size_t> indegree;
        std::map<long, std::vector<long>> children;
        for (const auto &entry : local) {
            indegree[entry.first] = 0;
        }
        for (const auto &entry : local) {
            std::set<long> seen;
            for (long parent : entry.second->parentIndexes) {
                const CompiledQuery *parentQuery = findTemplate(parent);
                if (parentQuery == nullptr) {
                    throw std::runtime_error("query references a missing parent template");
                }
                if (parentQuery->iteratorContextDriverIndexes == path
                    && local.find(parent) != local.end()
                    && seen.insert(parent).second) {
                    children[parent].push_back(entry.first);
                    ++indegree[entry.first];
                }
            }
        }
        std::set<long> available;
        for (const auto &entry : indegree) {
            if (entry.second == 0) {
                available.insert(entry.first);
            }
        }
        std::vector<const CompiledQuery *> ordered;
        ordered.reserve(plan.queries.size());
        while (!available.empty()) {
            const long index = *available.begin();
            available.erase(available.begin());
            ordered.push_back(local.at(index));
            for (long child : children[index]) {
                if (--indegree[child] == 0) {
                    available.insert(child);
                }
            }
        }
        if (ordered.size() != plan.queries.size()) {
            throw std::runtime_error("query context contains a dependency cycle");
        }
        plan.queries = std::move(ordered);
        for (auto &child : plan.children) {
            std::vector<long> childPath = path;
            childPath.push_back(child.first);
            sortContextPlan(*child.second, childPath);
        }
    }

    void openContext(const ContextPlan &plan, const std::shared_ptr<QueryContext> &context)
    {
        if (result.materializedQueries > maxMaterializedQueries
            || plan.queries.size() > maxMaterializedQueries - result.materializedQueries) {
            throw std::runtime_error("maximum materialized query count exceeded");
        }
        result.materializedQueries += plan.queries.size();

        std::vector<QueryInstance *> opened;
        opened.reserve(plan.queries.size());
        for (const CompiledQuery *query : plan.queries) {
            auto instance = std::make_unique<QueryInstance>();
            instance->query = query;
            instance->context = context;
            instance->key = instanceKey(query->index, context->lineage);
            if (instances.find(instance->key) != instances.end()) {
                throw std::runtime_error("duplicate runtime query instance " + instance->key);
            }
            QueryInstance *pointer = instance.get();
            instances.emplace(instance->key, std::move(instance));
            opened.push_back(pointer);
            ++pending;
        }

        for (QueryInstance *instance : opened) {
            for (long parentIndex : instance->query->parentIndexes) {
                const CompiledQuery *parentTemplate = findTemplate(parentIndex);
                if (parentTemplate == nullptr) {
                    throw std::runtime_error("query references a missing parent template");
                }
                const std::size_t sourceDepth = parentTemplate->iteratorContextDriverIndexes.size();
                if (sourceDepth > instance->context->frames.size()) {
                    throw std::runtime_error("query parent belongs to an inaccessible iterator context");
                }
                for (std::size_t depth = 0; depth < sourceDepth; ++depth) {
                    if (parentTemplate->iteratorContextDriverIndexes[depth]
                        != instance->context->frames[depth].driverIndex) {
                        throw std::runtime_error("query parent belongs to a sibling iterator context");
                    }
                }
                const std::string parentKey = instanceKey(
                    parentIndex,
                    contextLineage(instance->context->frames, sourceDepth));
                const auto parent = instances.find(parentKey);
                if (parent == instances.end()) {
                    throw std::runtime_error("query references an unmaterialized parent " + parentKey);
                }
                instance->parents.push_back(parent->second.get());
                parent->second->dependants.push_back(instance);
            }
        }
        for (QueryInstance *instance : opened) {
            refresh(*instance);
        }
    }

    long prepareAuxiliary(CompiledQuery query, AuxiliaryResultProcessor processor)
    {
        if (result.materializedQueries >= maxMaterializedQueries) {
            throw std::runtime_error("maximum materialized query count exceeded");
        }
        ++result.materializedQueries;
        ++lastAuxiliaryIndex;
        query.index = lastAuxiliaryIndex;
        auto stored = std::make_unique<CompiledQuery>(std::move(query));
        const CompiledQuery *pointer = stored.get();
        auxiliaryTemplates.push_back(std::move(stored));
        if (processor) {
            auxiliaryProcessors.emplace(pointer->index, std::move(processor));
        }

        auto instance = std::make_unique<QueryInstance>();
        instance->query = pointer;
        instance->context = std::make_shared<QueryContext>();
        instance->key = std::to_string(pointer->index) + "@";
        instance->state = InstanceState::Pending;
        QueryInstance *rawInstance = instance.get();
        instances.emplace(rawInstance->key, std::move(instance));
        preparedOutputs.push_back(rawInstance);
        ++pending;
        return pointer->index;
    }

    void enqueueAuxiliary(long index)
    {
        const auto found = instances.find(std::to_string(index) + "@");
        if (found == instances.end() || found->second->state != InstanceState::Pending) {
            throw std::runtime_error("unprepared pre-pipeline query " + std::to_string(index));
        }
        QueryInstance *producer = found->second.get();
        for (QueryInstance *output : preparedOutputs) {
            if (output != producer) {
                producer->outputs.push_back(output);
            }
        }
        preparedOutputs.clear();
        producer->state = InstanceState::Ready;
        ready.push_back(producer);
    }

    void refresh(QueryInstance &instance)
    {
        if (instance.state != InstanceState::Pending) {
            return;
        }
        bool allSucceeded = true;
        for (const QueryInstance *parent : instance.parents) {
            if (isTerminal(parent->state) && !isSuccessfulTerminal(parent->state)) {
                ++result.skippedQueries;
                instance.reason = "parent query failed";
                finish(instance, InstanceState::SkippedDependency);
                recordDiagnostic(instance, "skipped_dependency", instance.reason);
                return;
            }
            if (!isSuccessfulTerminal(parent->state)) {
                allSucceeded = false;
            }
        }
        if (allSucceeded) {
            instance.state = InstanceState::Ready;
            ready.push_back(&instance);
        }
    }

    static bool isTerminal(InstanceState state)
    {
        return state == InstanceState::Succeeded
            || state == InstanceState::SucceededEmpty
            || state == InstanceState::Failed
            || state == InstanceState::SkippedDependency
            || state == InstanceState::SkippedRender;
    }

    static bool isSuccessfulTerminal(InstanceState state)
    {
        return state == InstanceState::Succeeded;
    }

    void finish(QueryInstance &instance, InstanceState state)
    {
        instance.state = state;
        if (pending > 0) {
            --pending;
        }
        std::deque<QueryInstance *> queue;
        queue.push_back(&instance);
        while (!queue.empty()) {
            QueryInstance *completed = queue.front();
            queue.pop_front();
            for (QueryInstance *dependant : completed->dependants) {
                if (dependant->state != InstanceState::Pending) {
                    continue;
                }
                bool allSucceeded = true;
                bool blocked = false;
                for (QueryInstance *parent : dependant->parents) {
                    if (isTerminal(parent->state) && !isSuccessfulTerminal(parent->state)) {
                        blocked = true;
                        break;
                    }
                    if (!isSuccessfulTerminal(parent->state)) {
                        allSucceeded = false;
                    }
                }
                if (blocked) {
                    dependant->state = InstanceState::SkippedDependency;
                    if (pending > 0) {
                        --pending;
                    }
                    ++result.skippedQueries;
                    dependant->reason = "parent query failed";
                    recordDiagnostic(*dependant, "skipped_dependency", dependant->reason);
                    queue.push_back(dependant);
                } else if (allSucceeded) {
                    dependant->state = InstanceState::Ready;
                    ready.push_back(dependant);
                }
            }
        }
    }

    QueryInstance *popReady()
    {
        while (!ready.empty()) {
            QueryInstance *instance = ready.front();
            ready.pop_front();
            if (instance->state == InstanceState::Ready) {
                return instance;
            }
        }
        return nullptr;
    }

    void activateOne()
    {
        if (activations.empty()) {
            return;
        }
        ActivationCursor &cursor = activations.front();
        if (cursor.row >= cursor.driver->rows.size()) {
            activations.pop_front();
            return;
        }
        IteratorFrame frame;
        frame.driverIndex = cursor.driver->query->index;
        frame.rowOrdinal = cursor.row;
        frame.row = cursor.driver->rows[cursor.row];
        ++cursor.row;
        auto childContext = std::make_shared<QueryContext>();
        childContext->frames = cursor.driver->context->frames;
        childContext->frames.push_back(std::move(frame));
        childContext->lineage = contextLineage(childContext->frames, childContext->frames.size());
        openContext(*cursor.plan, childContext);
    }

    const QueryInstance *sourceInstance(const QueryInstance &instance, long index) const
    {
        const CompiledQuery *sourceTemplate = findTemplate(index);
        if (sourceTemplate == nullptr) {
            throw std::runtime_error("placeholder references a missing source query");
        }
        const std::size_t sourceDepth = sourceTemplate->iteratorContextDriverIndexes.size();
        if (sourceDepth > instance.context->frames.size()) {
            throw std::runtime_error("placeholder source belongs to an inaccessible iterator context");
        }
        for (std::size_t depth = 0; depth < sourceDepth; ++depth) {
            if (instance.context->frames[depth].driverIndex
                != sourceTemplate->iteratorContextDriverIndexes[depth]) {
                throw std::runtime_error("placeholder source belongs to a sibling iterator context");
            }
        }
        const auto source = instances.find(instanceKey(
            index,
            contextLineage(instance.context->frames, sourceDepth)));
        if (source == instances.end() || source->second->state != InstanceState::Succeeded) {
            throw std::runtime_error("placeholder source query is not available");
        }
        return source->second.get();
    }

    SqlValue resolvePlaceholder(QueryInstance &instance, const Placeholder &placeholder)
    {
        if (placeholder.type == "input") {
            const auto value = findRuntimeValue(overrides, schedule, placeholder.name);
            if (!value.has_value()) {
                throw std::runtime_error("input " + placeholder.name + " not found");
            }
            return *value;
        }
        if (placeholder.type == "iterator_row") {
            const RuntimeRow *row = rowAt(*instance.context, placeholder.depth);
            if (row == nullptr) {
                throw std::runtime_error("iterator row depth is outside the active context");
            }
            const auto value = row->find(placeholder.column);
            if (value == row->end()) {
                throw std::runtime_error("iterator row column " + placeholder.column + " was not returned");
            }
            return value->second.has_value() ? stringValue(*value->second) : nullValue();
        }

        const QueryInstance *source = sourceInstance(instance, placeholder.index);
        if (placeholder.type == "row") {
            if (placeholder.row < 0 || static_cast<std::size_t>(placeholder.row) >= source->rows.size()) {
                throw std::runtime_error("result row " + std::to_string(placeholder.row) + " does not exist");
            }
            const auto value = source->rows[static_cast<std::size_t>(placeholder.row)].find(placeholder.column);
            if (value == source->rows[static_cast<std::size_t>(placeholder.row)].end()) {
                throw std::runtime_error("result column " + placeholder.column + " was not returned");
            }
            return value->second.has_value() ? stringValue(*value->second) : nullValue();
        }

        SqlValue values;
        values.type = SqlValue::Type::List;
        for (const RuntimeRow &row : source->rows) {
            if (placeholder.type == "segment") {
                const auto segment = row.find(placeholder.segmentColumn);
                if (segment == row.end()) {
                    throw std::runtime_error("segment column " + placeholder.segmentColumn + " was not returned");
                }
                const SqlValue actual = segment->second.has_value()
                    ? stringValue(*segment->second)
                    : nullValue();
                const SqlValue expected = placeholder.segmentValueType == "null"
                    ? nullValue()
                    : (placeholder.segmentValueType == "bool"
                        ? SqlValue{SqlValue::Type::Boolean, placeholder.segmentValue, {}}
                        : (placeholder.segmentValueType == "integer" || placeholder.segmentValueType == "float"
                            ? SqlValue{SqlValue::Type::Number, placeholder.segmentValue, {}}
                            : stringValue(placeholder.segmentValue)));
                if (sqlValueText(actual) != sqlValueText(expected)) {
                    continue;
                }
            }
            const auto value = row.find(placeholder.column);
            if (value == row.end()) {
                throw std::runtime_error("result column " + placeholder.column + " was not returned");
            }
            values.values.push_back(value->second.has_value() ? stringValue(*value->second) : nullValue());
        }
        return values;
    }

    RenderedScheduleQuery render(QueryInstance &instance)
    {
        RenderedScheduleQuery result;
        result.index = instance.query->index;
        result.lineage = instance.context->lineage;
        if (instance.query->auxiliary && !instance.query->auxiliarySql.empty()) {
            result.sql = instance.query->auxiliarySql;
            return result;
        }
        result.sql = renderSqlTemplate(*instance.query, instance);
        for (const CompiledBind &bind : instance.query->binds) {
            if (bind.type == "constant") {
                result.bindValues[bind.name] = constantValue(bind);
                continue;
            }
            const Placeholder *placeholder = findPlaceholder(*instance.query, bind.token);
            if (placeholder == nullptr) {
                throw std::runtime_error("bind " + bind.name + " references a missing placeholder");
            }
            result.bindValues[bind.name] = resolvePlaceholder(instance, *placeholder);
        }
        return result;
    }

    std::string renderSqlTemplate(const CompiledQuery &query, QueryInstance &instance)
    {
        std::string result;
        std::size_t position = 0;
        while (position < query.sqlTemplate.size()) {
            if (query.sqlTemplate.compare(position, 2, "/*") == 0) {
                const std::size_t close = query.sqlTemplate.find("*/", position + 2);
                const std::size_t end = close == std::string::npos ? query.sqlTemplate.size() : close + 2;
                result.append(query.sqlTemplate, position, end - position);
                position = end;
                continue;
            }
            if (startsLineComment(query.sqlTemplate, position)) {
                const std::size_t end = lineCommentEnd(query.sqlTemplate, position);
                result.append(query.sqlTemplate, position, end - position);
                position = end;
                continue;
            }
            if (query.sqlTemplate[position] == '\'' || query.sqlTemplate[position] == '"'
                || query.sqlTemplate[position] == '`') {
                const char quote = query.sqlTemplate[position];
                const std::size_t end = quotedEnd(query.sqlTemplate, position);
                if (end >= query.sqlTemplate.size()) {
                    result.append(query.sqlTemplate, position, std::string::npos);
                    break;
                }
                const std::size_t innerStart = position + 1;
                const std::size_t innerLength = end - innerStart;
                const std::string inner = query.sqlTemplate.substr(innerStart, innerLength);
                const Placeholder *only = findPlaceholder(query, inner);
                const bool onlyRaw = inner.size() >= 6
                    && inner.compare(inner.size() - 6, 6, "|raw]") == 0;
                if (quote != '`' && only != nullptr && !onlyRaw) {
                    result += renderSqlValue(resolvePlaceholder(instance, *only));
                } else {
                    result.push_back(quote);
                    result += renderQuotedContent(query, instance, inner, quote);
                    result.push_back(quote);
                }
                position = end + 1;
                continue;
            }
            if (query.sqlTemplate.compare(position, 2, "%[") == 0) {
                const std::size_t close = query.sqlTemplate.find(']', position + 2);
                if (close == std::string::npos) {
                    throw std::runtime_error("unterminated SQL placeholder");
                }
                const std::string token = query.sqlTemplate.substr(position, close - position + 1);
                const Placeholder *placeholder = findPlaceholder(query, token);
                if (placeholder == nullptr) {
                    throw std::runtime_error("SQL placeholder descriptor was not found");
                }
                const bool raw = token.size() >= 6
                    && token.compare(token.size() - 6, 6, "|raw]") == 0;
                result += renderSqlValue(resolvePlaceholder(instance, *placeholder), raw);
                position = close + 1;
                continue;
            }
            result.push_back(query.sqlTemplate[position]);
            ++position;
        }
        return result;
    }

    std::string renderQuotedContent(
        const CompiledQuery &query,
        QueryInstance &instance,
        const std::string &text,
        char quote)
    {
        std::string result;
        std::size_t position = 0;
        while (position < text.size()) {
            if (text.compare(position, 2, "%[") != 0) {
                result.push_back(text[position++]);
                continue;
            }
            const std::size_t close = text.find(']', position + 2);
            if (close == std::string::npos) {
                throw std::runtime_error("unterminated quoted SQL placeholder");
            }
            const std::string token = text.substr(position, close - position + 1);
            const Placeholder *placeholder = findPlaceholder(query, token);
            if (placeholder == nullptr) {
                throw std::runtime_error("quoted SQL placeholder descriptor was not found");
            }
            const bool raw = token.size() >= 6
                && token.compare(token.size() - 6, 6, "|raw]") == 0;
            result += renderQuotedValue(resolvePlaceholder(instance, *placeholder), quote, raw);
            position = close + 1;
        }
        return result;
    }

    static std::string exactQueryKey(const RenderedScheduleQuery &query)
    {
        std::string key;
        auto writePart = [&key](const std::string &value) {
            key += std::to_string(value.size());
            key.push_back(':');
            key += value;
        };
        writePart(query.sql);
        for (const auto &entry : query.bindValues) {
            writePart(entry.first);
            if (entry.second.type == SqlValue::Type::List) {
                for (const SqlValue &item : entry.second.values) {
                    writePart(item.scalar);
                }
            } else {
                writePart(entry.second.scalar);
            }
        }
        return key;
    }

    void addCacheResult(QueryInstance &instance, const MainQueryRows &rows)
    {
        if (instance.cacheId.empty()) {
            return;
        }
        if (auxiliaryProcessors.find(instance.query->index) != auxiliaryProcessors.end()) {
            return;
        }
        CachedSqlResult cached;
        cached.resultType = instance.query->resultType;
        cached.allColumns = instance.query->allColumns;
        cached.allTables = instance.query->allTables;
        cached.sqlTemplate = instance.query->sqlTemplate;
        cached.skipPartCache = instance.query->skipPartCache;
        for (const CompiledBind &bind : instance.query->binds) {
            CachedBindTemplateEntry entry;
            entry.type = bind.type;
            entry.value = bind.type == "constant" ? bind.constantValue : bind.token;
            entry.constantType = bind.constantType;
            cached.bindTemplate[bind.name] = std::move(entry);
        }
        cached.columns = rows.columns;
        cached.rows = rows.rows;
        const auto existing = result.resultsByCacheId.find(instance.cacheId);
        if (existing == result.resultsByCacheId.end()) {
            result.resultsByCacheId.emplace(instance.cacheId, std::move(cached));
            newlyCachedIds.push_back(instance.cacheId);
            return;
        }
        CachedSqlResult &stored = existing->second;
        const bool sameProjection = queryCacheProjectionKey(stored) == queryCacheProjectionKey(cached);
        if (!sameProjection || stored.rows != cached.rows || stored.columns != cached.columns) {
            throw std::runtime_error("different schedule queries produced conflicting results for one PHP cache ID");
        }
        for (const std::string &table : cached.allTables) {
            if (std::find(stored.allTables.begin(), stored.allTables.end(), table) == stored.allTables.end()) {
                stored.allTables.push_back(table);
            }
        }
        std::sort(stored.allTables.begin(), stored.allTables.end());
    }

    void recordDiagnostic(QueryInstance &instance, const std::string &state, const std::string &reason)
    {
        if (!collectDiagnostics) {
            return;
        }
        if (instance.diagnosticRecorded) {
            return;
        }
        instance.diagnosticRecorded = true;
        QueryDiagnostic diagnostic;
        diagnostic.index = instance.query->index;
        diagnostic.auxiliary = instance.query->auxiliary;
        diagnostic.runtimeKey = instance.key;
        diagnostic.lineage = instance.context ? instance.context->lineage : std::string();
        diagnostic.iteratorContextDriverIndexes = instance.query->iteratorContextDriverIndexes;
        diagnostic.state = state;
        diagnostic.reason = reason;
        diagnostic.rowOrdinals = instance.context ? instance.context->rowOrdinals() : std::vector<long>{};
        diagnostic.sqlTemplate = instance.query->diagnosticSqlTemplate.empty()
            ? instance.query->sqlTemplate
            : instance.query->diagnosticSqlTemplate;
        diagnostic.sql = instance.rendered.sql.empty() ? instance.query->auxiliarySql : instance.rendered.sql;
        diagnostic.bindValues = instance.rendered.bindValues;
        for (const CompiledBind &bind : instance.query->binds) {
            CachedBindTemplateEntry entry;
            entry.type = bind.type;
            entry.value = bind.type == "constant" ? bind.constantValue : bind.token;
            entry.constantType = bind.constantType;
            diagnostic.bindTemplate[bind.name] = std::move(entry);
        }
        diagnostic.allTables = instance.query->allTables;
        diagnostic.allColumns = instance.query->allColumns;
        diagnostic.resultType = instance.query->resultType;
        diagnostic.skipPartCache = instance.query->skipPartCache;
        diagnostic.wasExecuted = instance.wasExecuted;
        diagnostic.queryTimeSec = instance.queryTimeSec;
        diagnostic.htmlBlock = instance.query->htmlBlock;
        diagnostic.cacheId = instance.cacheId;
        if (state == "succeeded" || state == "succeeded_empty") {
            const auto cached = result.resultsByCacheId.find(instance.cacheId);
            if (cached != result.resultsByCacheId.end()) {
                diagnostic.cacheValueYaml = encodeYaml(buildCachedSqlValue(cached->second));
                if (instance.query->resultType == "fetchAll") {
                    diagnostic.resultColumnValuesYaml = encodeYaml(buildResultColumnValues(cached->second));
                }
            }
        }
        diagnostic.cacheIdSession.clear();
        result.diagnostics.push_back(std::move(diagnostic));
    }

    void failUnemittedOutputs(QueryInstance &producer)
    {
        const std::string reason = producer.reason.empty()
            ? "producer emitted no result"
            : producer.reason;
        for (QueryInstance *output : producer.outputs) {
            if (output == nullptr || isTerminal(output->state)) {
                continue;
            }
            output->reason = reason;
            finish(*output, InstanceState::Failed);
            recordDiagnostic(*output, "failed", reason);
        }
    }

    void completeSuccess(QueryInstance &instance, MainQueryRows rows)
    {
        std::vector<RuntimeRow> runtimeRows;
        runtimeRows.reserve(rows.rows.size());
        for (const auto &row : rows.rows) {
            runtimeRows.push_back(makeRow(rows.columns, row));
        }
        addCacheResult(instance, rows);
        const bool hasRows = !rows.rows.empty();
        instance.rows = runtimeRows;
        finish(instance, hasRows ? InstanceState::Succeeded : InstanceState::SucceededEmpty);
        recordDiagnostic(instance, hasRows ? "succeeded" : "succeeded_empty", {});
        const auto processor = auxiliaryProcessors.find(instance.query->index);
        if (processor != auxiliaryProcessors.end()) {
            std::map<long, QueryInstance *> outputs;
            for (QueryInstance *output : instance.outputs) {
                if (output != nullptr && output->query != nullptr) {
                    outputs.emplace(output->query->index, output);
                }
            }
            for (AuxiliaryQueryResult output : processor->second(rows, {})) {
                const auto target = outputs.find(output.index);
                if (target == outputs.end()
                    || target->second->state != InstanceState::Pending) {
                    continue;
                }
                QueryInstance &child = *target->second;
                child.wasExecuted = false;
                child.queryTimeSec = 0;
                child.rendered = render(child);
                try {
                    child.cacheId = cacheId(child.rendered);
                } catch (...) {
                    child.cacheId.clear();
                }
                if (!output.error.empty()) {
                    child.reason = output.error;
                    finish(child, InstanceState::Failed);
                    recordDiagnostic(child, "failed", output.error);
                } else {
                    completeSuccess(child, std::move(output.rows));
                }
            }
        }
        failUnemittedOutputs(instance);
        if (hasRows) {
            ContextPlan *plan = planForPath(instance.query->iteratorContextDriverIndexes);
            if (plan != nullptr) {
                const auto children = plan->children.find(instance.query->index);
                if (children != plan->children.end()) {
                    activations.push_back(ActivationCursor{&instance, children->second.get(), 0});
                }
            }
        }
    }
};

bool isIntegerString(const std::string &value)
{
    if (value.empty()) {
        return false;
    }
    std::size_t position = value.front() == '-' ? 1 : 0;
    if (position == value.size()) {
        return false;
    }
    for (; position < value.size(); ++position) {
        if (value[position] < '0' || value[position] > '9') {
            return false;
        }
    }
    return true;
}

std::string phpStringForCacheBind(const SqlValue &value)
{
    switch (value.type) {
        case SqlValue::Type::Null:
            return "";
        case SqlValue::Type::Boolean:
            return value.scalar == "1" || value.scalar == "true" ? "1" : "";
        case SqlValue::Type::List:
            return "Array";
        case SqlValue::Type::Number:
        case SqlValue::Type::String:
            if (isIntegerString(value.scalar)) {
                long long integer = 0;
                const char *begin = value.scalar.data();
                const char *end = begin + value.scalar.size();
                const auto parsed = std::from_chars(begin, end, integer);
                if (parsed.ec == std::errc() && parsed.ptr == end) {
                    return std::to_string(integer);
                }
                if (parsed.ec == std::errc::result_out_of_range) {
                    return value.scalar.front() == '-'
                        ? std::to_string(std::numeric_limits<long long>::min())
                        : std::to_string(std::numeric_limits<long long>::max());
                }
            }
            return value.scalar;
    }
    return {};
}

std::string removeCacheWhitespace(const std::string &sql)
{
    std::string result;
    result.reserve(sql.size());
    for (std::size_t position = 0; position < sql.size();) {
        const unsigned char current = static_cast<unsigned char>(sql[position]);
        if (current == 0 || current == 0x0b || current == '\'' || current == '"' || current == '\\'
            || (current >= 0x09 && current <= 0x0d) || current == 0x20) {
            ++position;
            continue;
        }
        if (position + 1 < sql.size()
            && current == 0xc2
            && (static_cast<unsigned char>(sql[position + 1]) == 0x85
                || static_cast<unsigned char>(sql[position + 1]) == 0xa0)) {
            position += 2;
            continue;
        }
        if (position + 2 < sql.size()) {
            const unsigned char second = static_cast<unsigned char>(sql[position + 1]);
            const unsigned char third = static_cast<unsigned char>(sql[position + 2]);
            const bool unicodeSpace = (current == 0xe1 && second == 0x9a && third == 0x80)
                || (current == 0xe2 && second == 0x80
                    && ((third >= 0x80 && third <= 0x8a) || third == 0xa8 || third == 0xa9 || third == 0xaf))
                || (current == 0xe2 && second == 0x81 && third == 0x9f)
                || (current == 0xe3 && second == 0x80 && third == 0x80);
            if (unicodeSpace) {
                position += 3;
                continue;
            }
        }
        result.push_back(sql[position++]);
    }
    return result;
}

std::string normalizeInExpressions(std::string sql)
{
    // Hand-rolled equivalent of regex `in\((.*?)\)` (std::regex costs ~4 ms per
    // request here); the rewrite logic itself is unchanged.
    std::string result;
    result.reserve(sql.size());
    std::size_t position = 0;
    while (position < sql.size()) {
        if (position + 3 <= sql.size() && sql.compare(position, 3, "in(") == 0) {
            const std::size_t close = sql.find(')', position + 3);
            if (close != std::string::npos) {
                const std::string original = sql.substr(position + 3, close - position - 3);
                std::vector<std::string> values;
                std::size_t offset = 0;
                while (offset <= original.size()) {
                    const std::size_t comma = original.find(',', offset);
                    const std::size_t end = comma == std::string::npos ? original.size() : comma;
                    const std::string value = original.substr(offset, end - offset);
                    if (!value.empty()) {
                        values.push_back(value);
                    }
                    if (comma == std::string::npos) {
                        break;
                    }
                    offset = comma + 1;
                }
                if (values.size() < 2) {
                    result.append(sql, position, close - position + 1);
                } else {
                    std::sort(values.begin(), values.end());
                    values.erase(std::unique(values.begin(), values.end()), values.end());
                    result += "in(";
                    for (std::size_t index = 0; index < values.size(); ++index) {
                        if (index != 0) {
                            result.push_back(',');
                        }
                        result += values[index];
                    }
                    result.push_back(')');
                }
                position = close + 1;
                continue;
            }
        }
        result.push_back(sql[position++]);
    }
    return result;
}

std::string queryCacheProjectionKey(const CachedSqlResult &result)
{
    std::string key = result.resultType;
    if ((result.resultType == "fetchOne" || result.resultType == "fetchCol")
        && !result.allColumns.empty()) {
        key += ":" + result.allColumns.front();
    } else if (result.resultType == "fetchPairs" && result.allColumns.size() >= 2) {
        key += ":" + result.allColumns[0] + ":" + result.allColumns[1];
    }
    return key;
}

} // namespace

struct QueryGraphExecution::Impl {
    const CompiledSchedule &schedule;
    const RuntimeInputMap &inputs;
    QueryCacheIdFunction cacheId;
    QueryExecutionFunction execute;
    QueryAbortFunction abort;
    GraphRuntime runtime;
    QueryWorkers workers;
    std::size_t inFlight = 0;
    int concurrency;
    bool initialized = false;
    bool finished = false;
    bool cancelled = false;
    bool logPrint = false;
    bool collectDiagnostics = false;

    Impl(
        const CompiledSchedule &valueSchedule,
        const RuntimeInputMap &valueInputs,
        int valueConcurrency,
        int maxMaterializedQueries,
        QueryCacheIdFunction valueCacheId,
        QueryExecutionFunction valueExecute,
        QueryAbortFunction valueAbort,
        std::map<std::string, CachedSqlResult> initialResults,
        std::map<std::string, std::string> reusableQueries,
        bool valueLogPrint,
        bool valueCollectDiagnostics)
        : schedule(valueSchedule)
        , inputs(valueInputs)
        , cacheId(std::move(valueCacheId))
        , execute(std::move(valueExecute))
        , abort(std::move(valueAbort))
        , runtime(schedule, inputs, cacheId, maxMaterializedQueries)
        , workers(static_cast<std::size_t>(valueConcurrency), execute, abort)
        , concurrency(valueConcurrency)
        , logPrint(valueLogPrint)
        , collectDiagnostics(valueCollectDiagnostics)
    {
        runtime.result.resultsByCacheId = std::move(initialResults);
        runtime.result.reusableByExactQuery = std::move(reusableQueries);
        runtime.reusableByExactQuery = runtime.result.reusableByExactQuery;
        runtime.collectDiagnostics = collectDiagnostics;
    }

    void initialize()
    {
        if (initialized) {
            return;
        }
        runtime.buildPlan();
        const auto rootContext = std::make_shared<QueryContext>();
        if (runtime.rootPlan) {
            runtime.openContext(*runtime.rootPlan, rootContext);
        }
        initialized = true;
    }

    void processCompletion(QueryCompletion completion)
    {
        --inFlight;
        const auto found = runtime.instances.find(completion.instanceKey);
        if (found == runtime.instances.end() || found->second->state != InstanceState::InFlight) {
            throw std::runtime_error("query completion references an unknown runtime instance");
        }

        QueryInstance &instance = *found->second;
        instance.wasExecuted = true;
        instance.queryTimeSec = completion.queryTimeSec;
        if (!completion.error.empty()) {
            ++runtime.result.failedQueries;
            runtime.result.failureMessages.push_back(instance.key + ": " + completion.error);
            if (logPrint) {
                logLine("query " + instance.key + " failed: " + completion.error);
            }
            instance.reason = completion.error;
            runtime.finish(instance, InstanceState::Failed);
            runtime.recordDiagnostic(instance, "failed", completion.error);
            runtime.failUnemittedOutputs(instance);
            const std::string exactKey = exactQueryIdentity(instance.rendered);
            const auto receivers = runtime.inflightByExactQuery.find(exactKey);
            if (receivers != runtime.inflightByExactQuery.end()) {
                for (QueryInstance *receiver : receivers->second) {
                    if (receiver == &instance || receiver->state != InstanceState::InFlight) {
                        continue;
                    }
                    receiver->reason = completion.error;
                    runtime.finish(*receiver, InstanceState::Failed);
                    runtime.recordDiagnostic(*receiver, "failed", completion.error);
                }
                runtime.inflightByExactQuery.erase(receivers);
            }
            return;
        }

        runtime.completeSuccess(instance, std::move(completion.rows));
        if (instance.query->auxiliary) {
            return;
        }
        const std::string exactKey = exactQueryIdentity(instance.rendered);
        if (!instance.cacheId.empty()) {
            runtime.reusableByExactQuery[exactKey] = instance.cacheId;
        }
        const auto receivers = runtime.inflightByExactQuery.find(exactKey);
        if (receivers != runtime.inflightByExactQuery.end()) {
            const auto cached = runtime.result.resultsByCacheId.find(instance.cacheId);
            if (cached != runtime.result.resultsByCacheId.end()) {
                for (QueryInstance *receiver : receivers->second) {
                    if (receiver == &instance || receiver->state != InstanceState::InFlight) {
                        continue;
                    }
                    MainQueryRows rows{cached->second.columns, cached->second.rows};
                    runtime.completeSuccess(*receiver, std::move(rows));
                }
            }
            runtime.inflightByExactQuery.erase(receivers);
        }
    }

    bool advance(bool waitForCompletion)
    {
        if (finished || cancelled) {
            return false;
        }

        initialize();
        bool progressed = false;
        while (!finished && !cancelled) {
            QueryCompletion completion;
            if (workers.tryTake(completion)) {
                processCompletion(std::move(completion));
                progressed = true;
                continue;
            }

            if (!runtime.activations.empty()) {
                runtime.activateOne();
                progressed = true;
            }

            while (inFlight < static_cast<std::size_t>(concurrency)) {
                QueryInstance *instance = runtime.popReady();
                if (instance == nullptr) {
                    break;
                }

                try {
                    RenderedScheduleQuery rendered = runtime.render(*instance);
                    instance->rendered = rendered;
                    try {
                        instance->cacheId = cacheId(rendered);
                    } catch (...) {
                        instance->cacheId.clear();
                    }
                    const std::string exactKey = exactQueryIdentity(instance->rendered);
                    const auto reusable = runtime.reusableByExactQuery.find(exactKey);
                    if (!instance->query->auxiliary && reusable != runtime.reusableByExactQuery.end()) {
                        const auto cached = runtime.result.resultsByCacheId.find(reusable->second);
                        if (cached != runtime.result.resultsByCacheId.end()) {
                            MainQueryRows rows{cached->second.columns, cached->second.rows};
                            runtime.completeSuccess(*instance, std::move(rows));
                            progressed = true;
                            continue;
                        }
                    }
                    runtime.inflightByExactQuery[exactKey].push_back(instance);
                    instance->state = InstanceState::InFlight;
                    if (!instance->query->auxiliary && runtime.inflightByExactQuery[exactKey].size() > 1) {
                        progressed = true;
                        continue;
                    }
                    workers.submit(QueryTask{instance->key, rendered});
                    ++inFlight;
                    ++runtime.result.executedQueries;
                    progressed = true;
                } catch (const std::exception &exception) {
                    ++runtime.result.skippedQueries;
                    instance->reason = exception.what();
                    runtime.finish(*instance, InstanceState::SkippedRender);
                    runtime.recordDiagnostic(*instance, "skipped_render", exception.what());
                    progressed = true;
                }
            }

            if (runtime.pending == 0
                && runtime.activations.empty()
                && inFlight == 0) {
                finished = true;
                workers.cancelQueuedTasks();
                break;
            }

            if (inFlight == 0) {
                if (!runtime.activations.empty()) {
                    continue;
                }
                throw std::runtime_error("query dependency graph cannot make progress");
            }

            if (!waitForCompletion) {
                break;
            }

            completion = workers.take();
            processCompletion(std::move(completion));
            progressed = true;
        }
        return progressed;
    }

    void recordDiagnosticFailure(const std::string &error)
    {
        for (auto &entry : runtime.instances) {
            QueryInstance &instance = *entry.second;
            if (GraphRuntime::isTerminal(instance.state)) {
                continue;
            }
            instance.state = InstanceState::Failed;
            instance.reason = error;
            runtime.recordDiagnostic(instance, "failed", error);
        }
        runtime.pending = 0;
        runtime.ready.clear();
        runtime.activations.clear();
    }

    void cancelQueuedTasks()
    {
        if (cancelled) {
            return;
        }
        cancelled = true;
        workers.cancelQueuedTasks();
    }

    bool waitForCompletion(std::chrono::milliseconds timeout)
    {
        if (finished || cancelled) {
            return false;
        }
        initialize();
        return workers.waitForCompletion(timeout);
    }
};

QueryGraphExecution::QueryGraphExecution(
    const CompiledSchedule &schedule,
    const RuntimeInputMap &inputs,
    int concurrency,
    int maxMaterializedQueries,
    QueryCacheIdFunction cacheId,
    QueryExecutionFunction execute,
    QueryAbortFunction abort,
    std::map<std::string, CachedSqlResult> initialResults,
    std::map<std::string, std::string> reusableQueries,
    bool logPrint,
    bool collectDiagnostics)
{
    if (concurrency <= 0) {
        throw std::runtime_error("pipeline concurrency must be positive");
    }
    if (maxMaterializedQueries <= 0) {
        throw std::runtime_error("maximum materialized queries must be positive");
    }
    if (!cacheId || !execute) {
        throw std::runtime_error("query graph callbacks are required");
    }
    impl = std::make_unique<Impl>(
        schedule,
        inputs,
        concurrency,
        maxMaterializedQueries,
        std::move(cacheId),
        std::move(execute),
        std::move(abort),
        std::move(initialResults),
        std::move(reusableQueries),
        logPrint,
        collectDiagnostics);
}

QueryGraphExecution::~QueryGraphExecution()
{
    if (impl) {
        impl->cancelQueuedTasks();
    }
}

bool QueryGraphExecution::advance(bool waitForCompletion)
{
    return impl->advance(waitForCompletion);
}

bool QueryGraphExecution::waitForCompletion(std::chrono::milliseconds timeout)
{
    return impl->waitForCompletion(timeout);
}

std::vector<std::string> QueryGraphExecution::takeNewlyCachedIds()
{
    std::vector<std::string> result;
    result.swap(impl->runtime.newlyCachedIds);
    return result;
}

QueryGraphResult QueryGraphExecution::takeResult()
{
    return std::move(impl->runtime.result);
}

bool QueryGraphExecution::isFinished() const
{
    return impl->finished || impl->cancelled;
}

const QueryGraphResult &QueryGraphExecution::result() const
{
    return impl->runtime.result;
}

long QueryGraphExecution::prepareAuxiliary(CompiledQuery query, AuxiliaryResultProcessor processor)
{
    return impl->runtime.prepareAuxiliary(std::move(query), std::move(processor));
}

void QueryGraphExecution::enqueueAuxiliary(long index)
{
    impl->runtime.enqueueAuxiliary(index);
}

void QueryGraphExecution::recordDiagnosticFailure(const std::string &error)
{
    impl->recordDiagnosticFailure(error);
}

void QueryGraphExecution::cancelQueuedTasks()
{
    impl->cancelQueuedTasks();
}

PreparedMainQuery prepareMainQuery(const RenderedScheduleQuery &query)
{
    PreparedMainQuery result;
    std::size_t position = 0;
    while (position < query.sql.size()) {
        if (query.sql.compare(position, 2, "/*") == 0) {
            const std::size_t close = query.sql.find("*/", position + 2);
            const std::size_t end = close == std::string::npos ? query.sql.size() : close + 2;
            result.sql.append(query.sql, position, end - position);
            position = end;
            continue;
        }
        if (startsLineComment(query.sql, position)) {
            const std::size_t end = lineCommentEnd(query.sql, position);
            result.sql.append(query.sql, position, end - position);
            position = end;
            continue;
        }
        const char current = query.sql[position];
        if (current == '\'' || current == '"' || current == '`') {
            const std::size_t end = quotedEnd(query.sql, position);
            const std::size_t exclusive = end >= query.sql.size() ? query.sql.size() : end + 1;
            result.sql.append(query.sql, position, exclusive - position);
            position = exclusive;
            continue;
        }
        if (current != ':' || position + 1 >= query.sql.size()
            || !(std::isalnum(static_cast<unsigned char>(query.sql[position + 1]))
                || query.sql[position + 1] == '_' || query.sql[position + 1] == '$'
                || static_cast<unsigned char>(query.sql[position + 1]) >= 0x80)
            || (position > 0 && (std::isalnum(static_cast<unsigned char>(query.sql[position - 1]))
                || query.sql[position - 1] == '_' || query.sql[position - 1] == '$'
                || query.sql[position - 1] == ':'))) {
            result.sql.push_back(current);
            ++position;
            continue;
        }
        std::size_t end = position + 2;
        while (end < query.sql.size()) {
            const unsigned char value = static_cast<unsigned char>(query.sql[end]);
            if (!(std::isalnum(value) || value == '_' || value == '$' || value >= 0x80)) {
                break;
            }
            ++end;
        }
        const std::string name = query.sql.substr(position + 1, end - position - 1);
        auto bind = query.bindValues.find(name);
        if (bind == query.bindValues.end()) {
            bind = query.bindValues.find(":" + name);
        }
        if (bind == query.bindValues.end()) {
            throw std::runtime_error("value for named bind :" + name + " not found");
        }
        std::vector<SqlValue> values;
        if (bind->second.type == SqlValue::Type::List) {
            values = bind->second.values;
        } else {
            values.push_back(bind->second);
        }
        if (values.empty()) {
            throw std::runtime_error("named bind :" + name + " is an empty SQL list");
        }
        for (std::size_t index = 0; index < values.size(); ++index) {
            if (index != 0) {
                result.sql += ", ";
            }
            result.sql.push_back('?');
            switch (values[index].type) {
                case SqlValue::Type::Null:
                    result.bindValues.push_back(std::nullopt);
                    break;
                case SqlValue::Type::Boolean:
                    result.bindValues.push_back(values[index].scalar == "1" ? "1" : "0");
                    break;
                case SqlValue::Type::Number:
                case SqlValue::Type::String:
                    result.bindValues.push_back(values[index].scalar);
                    break;
                case SqlValue::Type::List:
                    throw std::runtime_error("nested SQL lists are not supported");
            }
        }
        position = end;
    }
    return result;
}

namespace {

// Renders a bind value the same way Go's renderSQLFormatted does for the
// prepared-query path: NULL for null, quoted+escaped text for strings, bare
// literal for numbers/booleans.
std::string renderInlineSqlValue(const SqlValue &value)
{
    switch (value.type) {
        case SqlValue::Type::Null:
            return "NULL";
        case SqlValue::Type::Boolean:
            return value.scalar == "1" || value.scalar == "true" ? "1" : "0";
        case SqlValue::Type::Number:
            return value.scalar;
        case SqlValue::Type::String: {
            std::string escaped;
            escaped.reserve(value.scalar.size() + 2);
            escaped.push_back('\'');
            for (const char character : value.scalar) {
                switch (character) {
                    case '\\': escaped += "\\\\"; break;
                    case '\0': escaped += "\\0"; break;
                    case '\n': escaped += "\\n"; break;
                    case '\r': escaped += "\\r"; break;
                    case '\x1a': escaped += "\\Z"; break;
                    case '\'': escaped += "''"; break;
                    default: escaped.push_back(character); break;
                }
            }
            escaped.push_back('\'');
            return escaped;
        }
        case SqlValue::Type::List:
            break;
    }
    throw std::runtime_error("nested SQL lists are not supported");
}

} // namespace

std::string renderMainQuerySql(const RenderedScheduleQuery &query)
{
    std::string result;
    result.reserve(query.sql.size() + 64);
    std::size_t position = 0;
    while (position < query.sql.size()) {
        if (query.sql.compare(position, 2, "/*") == 0) {
            const std::size_t close = query.sql.find("*/", position + 2);
            const std::size_t end = close == std::string::npos ? query.sql.size() : close + 2;
            result.append(query.sql, position, end - position);
            position = end;
            continue;
        }
        if (startsLineComment(query.sql, position)) {
            const std::size_t end = lineCommentEnd(query.sql, position);
            result.append(query.sql, position, end - position);
            position = end;
            continue;
        }
        const char current = query.sql[position];
        if (current == '\'' || current == '"' || current == '`') {
            const std::size_t end = quotedEnd(query.sql, position);
            const std::size_t exclusive = end >= query.sql.size() ? query.sql.size() : end + 1;
            result.append(query.sql, position, exclusive - position);
            position = exclusive;
            continue;
        }
        if (current != ':' || position + 1 >= query.sql.size()
            || !(std::isalnum(static_cast<unsigned char>(query.sql[position + 1]))
                || query.sql[position + 1] == '_' || query.sql[position + 1] == '$'
                || static_cast<unsigned char>(query.sql[position + 1]) >= 0x80)
            || (position > 0 && (std::isalnum(static_cast<unsigned char>(query.sql[position - 1]))
                || query.sql[position - 1] == '_' || query.sql[position - 1] == '$'
                || query.sql[position - 1] == ':'))) {
            result.push_back(current);
            ++position;
            continue;
        }
        std::size_t end = position + 2;
        while (end < query.sql.size()) {
            const unsigned char value = static_cast<unsigned char>(query.sql[end]);
            if (!(std::isalnum(value) || value == '_' || value == '$' || value >= 0x80)) {
                break;
            }
            ++end;
        }
        const std::string name = query.sql.substr(position + 1, end - position - 1);
        auto bind = query.bindValues.find(name);
        if (bind == query.bindValues.end()) {
            bind = query.bindValues.find(":" + name);
        }
        if (bind == query.bindValues.end()) {
            throw std::runtime_error("value for named bind :" + name + " not found");
        }
        std::vector<SqlValue> values;
        if (bind->second.type == SqlValue::Type::List) {
            values = bind->second.values;
        } else {
            values.push_back(bind->second);
        }
        if (values.empty()) {
            throw std::runtime_error("named bind :" + name + " is an empty SQL list");
        }
        for (std::size_t index = 0; index < values.size(); ++index) {
            if (index != 0) {
                result += ", ";
            }
            result += renderInlineSqlValue(values[index]);
        }
        position = end;
    }
    return result;
}

std::string normalizeNotIsNull(std::string sql)
{
    // Hand-rolled equivalent of regex `not\s+(.+?)\s+is\s+null` -> `$1 is not null`
    // (std::regex costs ~5 ms per request on this hot path).
    std::string result;
    result.reserve(sql.size());
    std::size_t position = 0;
    while (position < sql.size()) {
        if (position + 3 <= sql.size() && sql.compare(position, 3, "not") == 0) {
            std::size_t valueStart = position + 3;
            const std::size_t whitespaceStart = valueStart;
            while (valueStart < sql.size()
                && (sql[valueStart] == ' '
                    || (static_cast<unsigned char>(sql[valueStart]) >= 0x09
                        && static_cast<unsigned char>(sql[valueStart]) <= 0x0d))) {
                ++valueStart;
            }
            if (valueStart > whitespaceStart) {
                std::size_t candidate = valueStart;
                bool matched = false;
                while (candidate < sql.size()) {
                    if (candidate > valueStart) {
                        std::size_t isPosition = candidate;
                        const std::size_t secondWhitespace = isPosition;
                        while (isPosition < sql.size()
                            && (sql[isPosition] == ' '
                                || (static_cast<unsigned char>(sql[isPosition]) >= 0x09
                                    && static_cast<unsigned char>(sql[isPosition]) <= 0x0d))) {
                            ++isPosition;
                        }
                        if (isPosition > secondWhitespace && sql.compare(isPosition, 2, "is") == 0) {
                            std::size_t nullPosition = isPosition + 2;
                            const std::size_t thirdWhitespace = nullPosition;
                            while (nullPosition < sql.size()
                                && (sql[nullPosition] == ' '
                                    || (static_cast<unsigned char>(sql[nullPosition]) >= 0x09
                                        && static_cast<unsigned char>(sql[nullPosition]) <= 0x0d))) {
                                ++nullPosition;
                            }
                            if (nullPosition > thirdWhitespace
                                && sql.compare(nullPosition, 4, "null") == 0) {
                                result.append(sql, valueStart, candidate - valueStart);
                                result += " is not null";
                                position = nullPosition + 4;
                                matched = true;
                                break;
                            }
                        }
                    }
                    ++candidate;
                }
                if (matched) {
                    continue;
                }
            }
        }
        result.push_back(sql[position++]);
    }
    return result;
}

SqlCacheIdParts buildSqlCacheIdParts(
    const RenderedScheduleQuery &query,
    const CacheBindStringifier &bindStringifier)
{
    SqlCacheIdParts result;
    std::string sql = normalizeNotIsNull(lowerAscii(stripSqlComments(query.sql)));
    static const std::vector<std::string> uncacheableSubstrings = {
        "@@session",
        "@@global",
        "@@version",
        "`tsv`.`value` from `eav_attribute_option`",
        "config_hash",
    };
    for (const std::string &substring : uncacheableSubstrings) {
        if (sql.find(substring) != std::string::npos) {
            result.cacheable = false;
            return result;
        }
    }
    if (sql.compare(0, 5, "show ") == 0) {
        result.cacheable = false;
        return result;
    }

    std::size_t position = 0;
    while ((position = sql.find("ifnull", position)) != std::string::npos) {
        sql.replace(position, 6, "coalesce");
        position += 8;
    }
    position = 0;
    while ((position = sql.find("!=", position)) != std::string::npos) {
        sql.replace(position, 2, "<>");
        position += 2;
    }
    // Hand-rolled equivalents of regex `binary\s+(`?\w+`?)` and `(0,0)`/`(1,1)`
    // replacements; std::regex costs ~9 ms per request on this hot path.
    {
        std::string rewritten;
        rewritten.reserve(sql.size());
        const auto isSpace = [](unsigned char value) {
            return value == ' ' || (value >= 0x09 && value <= 0x0d);
        };
        std::size_t position = 0;
        while (position < sql.size()) {
            if (sql.compare(position, 6, "binary") == 0) {
                std::size_t cursor = position + 6;
                const std::size_t whitespaceStart = cursor;
                while (cursor < sql.size() && isSpace(static_cast<unsigned char>(sql[cursor]))) {
                    ++cursor;
                }
                if (cursor > whitespaceStart) {
                    const std::size_t nameStart = cursor;
                    if (cursor < sql.size() && sql[cursor] == '`') {
                        ++cursor;
                    }
                    const std::size_t wordStart = cursor;
                    while (cursor < sql.size()
                        && (std::isalnum(static_cast<unsigned char>(sql[cursor]))
                            || sql[cursor] == '_')) {
                        ++cursor;
                    }
                    if (cursor > wordStart) {
                        if (sql[nameStart] == '`' && cursor < sql.size() && sql[cursor] == '`') {
                            ++cursor;
                        }
                        rewritten += "cast(";
                        rewritten.append(sql, nameStart, cursor - nameStart);
                        rewritten += " as binary)";
                        position = cursor;
                        continue;
                    }
                }
            }
            rewritten.push_back(sql[position++]);
        }
        sql = std::move(rewritten);
    }
    sql = removeCacheWhitespace(sql);
    {
        std::string rewritten;
        rewritten.reserve(sql.size());
        std::size_t position = 0;
        while (position < sql.size()) {
            if (sql.compare(position, 5, "(0,0)") == 0) {
                rewritten += "(0)";
                position += 5;
                continue;
            }
            if (sql.compare(position, 5, "(1,1)") == 0) {
                rewritten += "(1)";
                position += 5;
                continue;
            }
            rewritten.push_back(sql[position++]);
        }
        sql = std::move(rewritten);
    }
    result.normalizedSql = normalizeInExpressions(std::move(sql));

    for (const auto &entry : query.bindValues) {
        std::string name = entry.first;
        if (!name.empty() && name.front() == ':') {
            name.erase(name.begin());
        }
        result.bindEntries.push_back(name + ": " + (bindStringifier
            ? bindStringifier(entry.second)
            : phpStringForCacheBind(entry.second)));
    }
    return result;
}

QueryGraphResult executeQueryGraph(
    const CompiledSchedule &schedule,
    const RuntimeInputMap &inputs,
    int concurrency,
    int maxMaterializedQueries,
    const QueryCacheIdFunction &cacheId,
    const QueryExecutionFunction &execute,
    const QueryAbortFunction &abort)
{
    QueryGraphExecution execution(
        schedule,
        inputs,
        concurrency,
        maxMaterializedQueries,
        cacheId,
        execute,
        abort);
    while (!execution.isFinished()) {
        execution.advance(true);
    }
    return execution.result();
}

} // namespace detail
} // namespace m2energetic
