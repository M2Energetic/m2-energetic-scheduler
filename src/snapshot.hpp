// Internal scheduler data structures. These types do not depend on PHP APIs.
#pragma once

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace m2energetic {
namespace detail {

struct Placeholder {
    std::string token;
    std::string type;
    std::string name;
    std::string column;
    std::string segmentColumn;
    std::string literalType;
    std::string segmentValueType;
    std::string segmentValue;
    long index = 0;
    long row = 0;
    long depth = -1;
};

struct CompiledBind {
    std::string name;
    std::string type;
    std::string token;
    std::string constantType;
    std::string constantValue;
};

struct MetadataValue {
    std::string name;
    std::string type;
    std::string value;
    std::vector<std::optional<std::string>> arrayValues;
};

using InputMap = std::map<std::string, MetadataValue>;

struct CompiledConcept {
    std::string tableName;
    std::string columnName;
    std::string sqlTemplate;
    std::vector<std::string> bindVariables;
    std::string resultType;
};

struct CompiledSqlToken {
    std::size_t offset = 0;
    std::size_t length = 0;
    std::string token;
    bool raw = false;
};

struct CompiledQuery {
    long index = 0;
    long inputIndex = 0;
    std::string sqlTemplate;
    std::string diagnosticSqlTemplate;
    std::string auxiliarySql;
    bool auxiliary = false;
    bool skipPartCache = false;
    std::string resultType;
    std::string htmlBlock;
    std::vector<std::string> allTables;
    std::vector<std::string> allColumns;
    std::vector<Placeholder> placeholders;
    std::vector<CompiledBind> binds;
    std::vector<long> parentIndexes;
    std::vector<long> iteratorContextDriverIndexes;
    std::vector<CompiledSqlToken> tokens;
};

struct CompiledSchedule {
    std::string path;
    std::string scheduleName;
    std::string variation;
    std::string fullActionName;
    std::string productType;
    bool isGuest = false;
    bool isColdRequest = false;
    bool isHyva = false;
    bool hasProductAttributesHtmlBlock = false;
    long productAttributesHtmlBlockSqlTemplateId = 0;
    bool hasProductAttributesHtmlBlockValue = false;
    bool hasCategoriesBreadcrumbHtmlBlock = false;
    long categoriesBreadcrumbHtmlBlockSqlTemplateId = 0;
    bool hasCategoriesBreadcrumbHtmlBlockValue = false;
    std::vector<CompiledConcept> concepts;
    InputMap inputs;
    std::vector<CompiledQuery> queries;
};

struct ScheduleSnapshot {
    std::string root;
    int pipelineConcurrency = 4;
    int maxMaterializedQueries = 10000;
    std::vector<CompiledSchedule> schedules;
    std::size_t queryCount = 0;
};

} // namespace detail
} // namespace m2energetic
