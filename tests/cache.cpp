#include "cache.hpp"
#include "hash.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

using namespace m2energetic::detail;

void assertTrue(bool value, const std::string &message)
{
    if (!value) {
        throw std::runtime_error(message);
    }
}

CachedSqlResult sampleResult()
{
    CachedSqlResult result;
    result.resultType = "fetchAll";
    result.columns = {"entity_id", "name"};
    result.allColumns = {"entity_id", "name"};
    result.allTables = {"catalog_product_entity"};
    result.rows = {
        {std::string("10"), std::string("alpha")},
        {std::string("20"), std::optional<std::string>()},
    };
    return result;
}

void testBindEncodingAndCacheId()
{
    RenderedScheduleQuery query;
    query.sql = "SELECT value FROM catalog_product_entity WHERE entity_id = :entity_id";
    query.bindValues["entity_id"] = SqlValue{SqlValue::Type::Number, "10", {}};
    const std::string id = buildQueryCacheId("session-1", "md5", query);
    assertTrue(id.size() == 32, "md5 cache ID must be 32 hex characters");
    assertTrue(id == buildQueryCacheId("session-1", "MD5", query), "algorithm normalization");
    const std::string xxh3 = buildQueryCacheId("session-1", "xxh3", query);
    assertTrue(xxh3.size() == 16, "xxh3 cache ID must be 16 hex characters");

    RenderedScheduleQuery floatQuery;
    floatQuery.sql = "SELECT :value";
    floatQuery.bindValues["value"] = SqlValue{SqlValue::Type::Number, "1.2345678901234567", true, {}};
    const std::string floatId = buildQueryCacheId("session-1", "xxh3", floatQuery);
    RenderedScheduleQuery expectedQuery;
    expectedQuery.sql = "SELECT :value";
    expectedQuery.bindValues["value"] = SqlValue{SqlValue::Type::String, "1.2345678901235", {}};
    assertTrue(floatId == buildQueryCacheId("session-1", "xxh3", expectedQuery), "PHP float precision bind");
}

void testCachedValues()
{
    const CachedSqlResult result = sampleResult();
    const YamlNode all = buildCachedSqlValue(result);
    assertTrue(all.type == YamlNode::Type::Sequence && all.sequence.size() == 2, "fetchAll rows");
    assertTrue(all.sequence[0].find("entity_id")->value == "10", "fetchAll first row");

    CachedSqlResult one = result;
    one.resultType = "fetchOne";
    one.allColumns = {"name"};
    const YamlNode oneValue = buildCachedSqlValue(one);
    assertTrue(oneValue.type == YamlNode::Type::Scalar && oneValue.value == "alpha", "fetchOne");

    CachedSqlResult empty = one;
    empty.rows.clear();
    assertTrue(buildCachedSqlValue(empty).value == "__CACHED_FALSE__", "fetchOne empty");

    CachedSqlResult pairs = result;
    pairs.resultType = "fetchPairs";
    pairs.allColumns = {"entity_id", "name"};
    const YamlNode pairValue = buildCachedSqlValue(pairs);
    assertTrue(pairValue.type == YamlNode::Type::Mapping && pairValue.mapping.size() == 2, "fetchPairs");
    assertTrue(pairValue.mapping[0].first == "10" && pairValue.mapping[0].second.value == "alpha", "fetchPairs first");
}


void testCacheIdNormalizationMatchesPhpAndGo()
{
    RenderedScheduleQuery first;
    first.sql = "SELECT 1 FROM t WHERE a = :a AND b != :b AND (c IS NOT NULL OR d IN (:c, :d))";
    first.bindValues["a"] = SqlValue{SqlValue::Type::Number, "001", {}};
    first.bindValues["b"] = SqlValue{SqlValue::Type::String, "it's", {}};
    first.bindValues["c"] = SqlValue{SqlValue::Type::List, "x", {}};
    first.bindValues["c"].values = {
        SqlValue{SqlValue::Type::String, "2", {}},
        SqlValue{SqlValue::Type::String, "1", {}},
        SqlValue{SqlValue::Type::String, "1", {}},
    };
    first.bindValues["d"] = SqlValue{SqlValue::Type::Null, "", {}};

    RenderedScheduleQuery equivalent = first;
    equivalent.sql = "select 1 from t where a=:a and b<>:b and (c is not null or d in (:d,:c,:c))";
    assertTrue(buildQueryCacheId("session", "md5", first)
            == buildQueryCacheId("session", "md5", equivalent),
        "cache ID must normalize case, whitespace, != and IN list duplicates");

    RenderedScheduleQuery comment = first;
    comment.sql = "SELECT 1 /* ignored */ FROM t WHERE a = :a AND b != :b AND (c IS NOT NULL OR d IN (:c, :d)) -- tail";
    assertTrue(buildQueryCacheId("session", "md5", first)
            == buildQueryCacheId("session", "md5", comment),
        "cache ID must ignore SQL comments consistently");

    RenderedScheduleQuery withNotIsNull = first;
    withNotIsNull.sql = "SELECT 1 FROM t WHERE a = :a AND b != :b AND (NOT c IS NULL OR d IN (:c, :d))";
    assertTrue(buildQueryCacheId("session", "md5", first)
            == buildQueryCacheId("session", "md5", withNotIsNull),
        "cache ID must normalize NOT ... IS NULL expression");
}
}

int main()
{
    try {
        testBindEncodingAndCacheId();
        testCachedValues();
        testCacheIdNormalizationMatchesPhpAndGo();
    } catch (const std::exception &exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "M2EnergeticScheduler cache tests passed\n";
    return EXIT_SUCCESS;
}
