#include "pre_pipeline.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace m2energetic::detail;

void assertTrue(bool value, const std::string &message)
{
    if (!value) {
        throw std::runtime_error(message);
    }
}

CompiledSchedule productAttributesSchedule()
{
    CompiledSchedule schedule;
    schedule.hasProductAttributesHtmlBlock = true;
    schedule.productAttributesHtmlBlockSqlTemplateId = 1;
    return schedule;
}

void testProductAttributesBuildsCompositeProducerAndPerAttributeOutputs()
{
    CurrentProductData product;
    product.attributeOptionIds["13"] = {"300"};
    product.attributeOptionIds["12"] = {"202", "201", "201"};
    product.attributeOptionIds["14"] = {""};

    const PrePipelinePlan plan = buildPrePipelinePlan(
        productAttributesSchedule(), product, "mage_", 1901);
    assertTrue(plan.queries.size() == 1, "product attributes must use one composite producer query");

    const PrePipelineAuxiliary &auxiliary = plan.queries.front();
    assertTrue(auxiliary.outputs.size() == 3,
        "each eligible frontend attribute needs a synthetic output query");
    assertTrue(auxiliary.outputs[0].partitionValue == "12",
        "attribute outputs must be ordered by attribute ID");
    assertTrue(auxiliary.outputs[0].query.auxiliarySql.find("attribute_id` = '12'") != std::string::npos,
        "per-attribute SQL must retain its concrete attribute ID");
    assertTrue(auxiliary.outputs[0].query.auxiliarySql.find("option_id` IN('201', '202')") != std::string::npos,
        "per-attribute SQL must deduplicate and sort option IDs: " + auxiliary.outputs[0].query.auxiliarySql);
    assertTrue(auxiliary.outputs[0].query.auxiliary,
        "synthetic output queries must be marked auxiliary");
    assertTrue(auxiliary.outputs[0].query.skipPartCache == false,
        "synthetic output queries must stay exportable to the PHP part cache");

    assertTrue(auxiliary.producer.skipPartCache == true,
        "the composite producer must skip the part cache like the Go pre-pipeline");
    assertTrue(auxiliary.producer.sqlTemplate ==
        "SELECT `main_table`.*, `tdv`.`value` AS `default_value`, `tsv`.`value` AS `store_default_value`, "
        "IF(tsv.value_id > 0, tsv.value, tdv.value) AS `value` FROM `{{{table_prefix}}}eav_attribute_option` AS `main_table`"
        " INNER JOIN `{{{table_prefix}}}eav_attribute_option_value` AS `tdv` ON tdv.option_id = main_table.option_id"
        " LEFT JOIN `{{{table_prefix}}}eav_attribute_option_value` AS `tsv` ON tsv.option_id = main_table.option_id"
        " AND tsv.store_id = '{{{store_id}}}' WHERE (`main_table`.`attribute_id` IN ({{{attribute_ids}}}))"
        " AND (`main_table`.`option_id` IN({{{option_ids}}})) AND (tdv.store_id = 0)"
        " ORDER BY main_table.sort_order ASC, `value` ASC -- initiator: M2Energetic scheduler",
        "the producer must keep the Go composite SQL template verbatim");
    assertTrue(auxiliary.producer.auxiliarySql.find("attribute_id` IN ('12', '13', '14')") != std::string::npos,
        "composite SQL must include every attribute output");
    assertTrue(auxiliary.producer.auxiliarySql.find("option_id` IN('201', '202', '300')") != std::string::npos,
        "composite SQL must use the sorted union of real option IDs");
    assertTrue(auxiliary.producer.auxiliarySql.find("{{{") == std::string::npos,
        "rendered composite SQL must not contain unresolved template values");
    assertTrue(auxiliary.producer.allTables == std::vector<std::string>({
        "mage_eav_attribute_option", "mage_eav_attribute_option_value"}),
        "the producer must carry all source tables for the table blacklist");
    assertTrue(plan.materializedQueryCount() == 4,
        "the composite task and all synthetic result queries count toward materialization");
}

void testProductAttributesWithoutOptionIdsProduceNothing()
{
    CurrentProductData product;
    product.attributeOptionIds["14"] = {""};
    const PrePipelinePlan plan = buildPrePipelinePlan(
        productAttributesSchedule(), product, "mage_", 1901);
    assertTrue(plan.queries.empty(),
        "without any real option ID the composite cannot emit synthetic outputs");
}

void testInvalidProductAttributeTemplateIdIsRejected()
{
    CompiledSchedule schedule = productAttributesSchedule();
    schedule.productAttributesHtmlBlockSqlTemplateId = 7;
    CurrentProductData product;
    product.attributeOptionIds["12"] = {"201"};
    bool rejected = false;
    try {
        buildPrePipelinePlan(schedule, product, "mage_", 1901);
    } catch (const std::runtime_error &exception) {
        rejected = std::string(exception.what())
            == "invalid product attributes html block sql template id: 7";
    }
    assertTrue(rejected, "unknown template ids must fail like the Go pre-pipeline");
}

void testCategoryBreadcrumbBuildsProducerAndScalarOutputs()
{
    CompiledSchedule schedule;
    schedule.hasCategoriesBreadcrumbHtmlBlock = true;
    schedule.categoriesBreadcrumbHtmlBlockSqlTemplateId = 2;

    CurrentProductData product;
    product.categoriesPaths[20] = {"3", "2"};
    product.categoriesPaths[21] = {"2", "4"};

    const PrePipelinePlan plan = buildPrePipelinePlan(schedule, product, "mage_", 1901);
    assertTrue(plan.queries.size() == 1, "category rewrites must use one composite producer query");

    const PrePipelineAuxiliary &auxiliary = plan.queries.front();
    assertTrue(auxiliary.outputs.size() == 3, "category paths must deduplicate category IDs");
    assertTrue(auxiliary.outputs[0].partitionColumn == "entity_id",
        "category outputs must partition on entity_id");
    assertTrue(auxiliary.outputs[0].partitionValue == "2",
        "category outputs must have stable ID order");
    assertTrue(auxiliary.outputs[0].query.auxiliarySql.find("redirect_type` IN (0)") != std::string::npos,
        "template variation 2 must preserve its redirect filter");
    assertTrue(auxiliary.producer.auxiliarySql.find("entity_id` IN ('2', '3', '4')") != std::string::npos,
        "composite SQL must use the sorted union of category IDs");
    assertTrue(auxiliary.producer.skipPartCache == true,
        "the category producer must skip the part cache");
    assertTrue(plan.materializedQueryCount() == 4,
        "the composite task and all category result queries count toward materialization");
}

void testEnqueuePrePipelineRegistersAuxiliaryQueriesInTheGraph()
{
    CurrentProductData product;
    product.attributeOptionIds["12"] = {"201"};
    product.attributeOptionIds["13"] = {"300"};
    PrePipelinePlan plan = buildPrePipelinePlan(
        productAttributesSchedule(), product, "mage_", 1901);

    CompiledSchedule schedule;
    schedule.queries.push_back([]() {
        CompiledQuery query;
        query.index = 0;
        query.sqlTemplate = "SELECT 1";
        query.resultType = "fetchAll";
        return query;
    }());

    std::vector<std::string> executed;
    QueryGraphExecution execution(
        schedule,
        {},
        1,
        10,
        [](const RenderedScheduleQuery &rendered) {
            return "cache:" + rendered.sql;
        },
        [&](const RenderedScheduleQuery &rendered, std::size_t) {
            executed.push_back(rendered.sql);
            if (rendered.sql.find("attribute_id` IN (") != std::string::npos) {
                return MainQueryRows{
                    {"attribute_id", "option_id", "value"},
                    {
                        {std::optional<std::string>("12"), std::optional<std::string>("201"), std::optional<std::string>("red")},
                        {std::optional<std::string>("13"), std::optional<std::string>("300"), std::optional<std::string>("large")},
                    },
                };
            }
            return MainQueryRows{{"id"}, {{std::optional<std::string>("1")}}};
        });

    const std::size_t enqueued = enqueuePrePipeline(plan, execution);
    assertTrue(enqueued == 1, "one composite producer must be enqueued");

    while (!execution.isFinished()) {
        execution.advance(true);
    }

    const QueryGraphResult &result = execution.result();
    assertTrue(executed.size() == 2,
        "the graph must execute the composite producer and the main query; got " + std::to_string(executed.size()));
    assertTrue(result.executedQueries == 2,
        "auxiliary producer execution must be counted by the same graph");
    assertTrue(result.failedQueries == 0, "auxiliary completion must not fail");

    const PrePipelineAuxiliary &auxiliary = plan.queries.front();
    assertTrue(result.resultsByCacheId.count("cache:" + auxiliary.outputs[0].query.auxiliarySql) == 1,
        "the first attribute output must be cached under its own PHP cache ID");
    assertTrue(result.resultsByCacheId.count("cache:" + auxiliary.outputs[1].query.auxiliarySql) == 1,
        "the second attribute output must be cached under its own PHP cache ID");
    assertTrue(result.resultsByCacheId.count("cache:" + auxiliary.producer.auxiliarySql) == 0,
        "the composite producer must not be exported to the part cache");

    const CachedSqlResult &first = result.resultsByCacheId.at("cache:" + auxiliary.outputs[0].query.auxiliarySql);
    assertTrue(first.rows.size() == 1 && first.rows.front()[1] == std::optional<std::string>("201"),
        "the first attribute output must receive only its own option rows");
    assertTrue(first.allTables == auxiliary.producer.allTables,
        "synthetic outputs must carry the producer source tables");
    const CachedSqlResult &second = result.resultsByCacheId.at("cache:" + auxiliary.outputs[1].query.auxiliarySql);
    assertTrue(second.rows.size() == 1 && second.rows.front()[1] == std::optional<std::string>("300"),
        "the second attribute output must receive only its own option rows");

    std::size_t auxiliaryDiagnostics = 0;
    std::size_t succeededOutputs = 0;
    for (const QueryDiagnostic &diagnostic : result.diagnostics) {
        if (diagnostic.auxiliary) {
            ++auxiliaryDiagnostics;
            assertTrue(diagnostic.state == "succeeded", "auxiliary diagnostics must record success");
        }
        if (!diagnostic.auxiliary && diagnostic.index == 0) {
            assertTrue(diagnostic.state == "succeeded", "the main query must still succeed");
        }
        if (diagnostic.auxiliary && diagnostic.wasExecuted) {
            ++succeededOutputs;
        }
    }
    assertTrue(auxiliaryDiagnostics == 3,
        "diagnostics must cover the producer and both synthetic outputs; got " + std::to_string(auxiliaryDiagnostics));
    assertTrue(succeededOutputs == 1,
        "only the composite producer may be marked as executed");

    const QueryGraphResult summarized = summarizePrePipeline(result);
    assertTrue(summarized.resultsByCacheId.size() == 2,
        "the pre-pipeline summary must expose the synthetic outputs only");
    assertTrue(summarized.executedQueries == 1,
        "the pre-pipeline summary must count the executed producer");
    assertTrue(summarized.cacheIdSample == "cache:" + auxiliary.outputs[0].query.auxiliarySql,
        "the pre-pipeline summary must sample the first synthetic output");
}

void testCategoryRowsAreProjectedPerCategoryThroughTheGraph()
{
    CompiledSchedule schedule;
    schedule.hasCategoriesBreadcrumbHtmlBlock = true;
    schedule.categoriesBreadcrumbHtmlBlockSqlTemplateId = 1;
    CurrentProductData product;
    product.categoriesPaths[20] = {"2", "3"};
    product.categoriesPaths[21] = {"3", "4"};
    PrePipelinePlan plan = buildPrePipelinePlan(schedule, product, "mage_", 1901);

    CompiledSchedule mainSchedule;
    QueryGraphExecution execution(
        mainSchedule,
        {},
        1,
        10,
        [](const RenderedScheduleQuery &rendered) {
            return "category-cache:" + rendered.sql;
        },
        [](const RenderedScheduleQuery &rendered, std::size_t) {
            assertTrue(rendered.sql.find("entity_id` IN ('2', '3', '4')") != std::string::npos,
                "the producer must query the union of category IDs");
            return MainQueryRows{
                {"entity_id", "request_path"},
                {
                    {std::optional<std::string>("2"), std::optional<std::string>("two.html")},
                    {std::optional<std::string>("3"), std::optional<std::string>("three.html")},
                },
            };
        });
    enqueuePrePipeline(plan, execution);
    while (!execution.isFinished()) {
        execution.advance(true);
    }

    const QueryGraphResult &result = execution.result();
    assertTrue(result.resultsByCacheId.size() == 3,
        "every category ID needs a cache result, including categories with no rewrites");
    for (const PrePipelineOutput &output : plan.queries.front().outputs) {
        const auto cached = result.resultsByCacheId.find("category-cache:" + output.query.auxiliarySql);
        assertTrue(cached != result.resultsByCacheId.end(), "a category output was not cached");
        assertTrue(cached->second.allTables == std::vector<std::string>{"mage_url_rewrite"},
            "category cache entries must preserve their source table for blacklist checks");
        if (output.partitionValue == "2") {
            assertTrue(cached->second.rows.size() == 1, "category 2 must receive only its own rewrite rows");
        } else if (output.partitionValue == "3") {
            assertTrue(cached->second.rows.size() == 1, "category 3 must receive only its own rewrite rows");
        } else {
            assertTrue(cached->second.rows.empty(), "categories without rewrite rows must cache an empty result");
        }
    }
}

void testAuxiliaryProducerFailureFailsUnemittedOutputs()
{
    CurrentProductData product;
    product.attributeOptionIds["12"] = {"201"};
    PrePipelinePlan plan = buildPrePipelinePlan(
        productAttributesSchedule(), product, "mage_", 1901);

    CompiledSchedule schedule;
    schedule.queries.push_back([]() {
        CompiledQuery query;
        query.index = 0;
        query.sqlTemplate = "SELECT main";
        query.resultType = "fetchAll";
        return query;
    }());

    QueryGraphExecution execution(
        schedule,
        {},
        1,
        10,
        [](const RenderedScheduleQuery &rendered) {
            return "cache:" + rendered.sql;
        },
        [](const RenderedScheduleQuery &rendered, std::size_t) {
            if (rendered.sql.find("attribute_id` IN (") != std::string::npos) {
                throw std::runtime_error("composite query failed");
            }
            return MainQueryRows{{"id"}, {{std::optional<std::string>("1")}}};
        });
    enqueuePrePipeline(plan, execution);
    while (!execution.isFinished()) {
        execution.advance(true);
    }

    const QueryGraphResult &result = execution.result();
    assertTrue(result.failedQueries == 1, "the producer failure must be counted once");
    bool producerFailed = false;
    bool outputFailed = false;
    for (const QueryDiagnostic &diagnostic : result.diagnostics) {
        if (!diagnostic.auxiliary) {
            continue;
        }
        if (diagnostic.wasExecuted) {
            producerFailed = diagnostic.state == "failed"
                && diagnostic.reason == "composite query failed";
        } else {
            outputFailed = diagnostic.state == "failed"
                && diagnostic.reason == "composite query failed";
        }
    }
    assertTrue(producerFailed, "the producer must be diagnosed as failed with the SQL error");
    assertTrue(outputFailed, "unemitted synthetic outputs must be diagnosed as failed with the producer error");
    assertTrue(result.resultsByCacheId.size() == 1 && result.resultsByCacheId.count("cache:SELECT main") == 1,
        "only the independent main query may be cached when the producer fails");
}

void testPreparedAuxiliaryQueriesCountTowardTheMaterializationLimit()
{
    CurrentProductData product;
    product.attributeOptionIds["12"] = {"201"};
    product.attributeOptionIds["13"] = {"300"};
    PrePipelinePlan plan = buildPrePipelinePlan(
        productAttributesSchedule(), product, "mage_", 1901);

    CompiledSchedule schedule;
    schedule.queries.push_back([]() {
        CompiledQuery query;
        query.index = 0;
        query.sqlTemplate = "SELECT main";
        query.resultType = "fetchAll";
        return query;
    }());

    QueryGraphExecution execution(
        schedule,
        {},
        1,
        2,
        [](const RenderedScheduleQuery &rendered) {
            return "cache:" + rendered.sql;
        },
        [](const RenderedScheduleQuery &, std::size_t) {
            return MainQueryRows{};
        });
    bool rejected = false;
    try {
        enqueuePrePipeline(plan, execution);
    } catch (const std::runtime_error &exception) {
        rejected = std::string(exception.what()) == "maximum materialized query count exceeded";
    }
    assertTrue(rejected,
        "pre-pipeline auxiliary queries must share the runtime materialization limit");
}

} // namespace

int main()
{
    try {
        testProductAttributesBuildsCompositeProducerAndPerAttributeOutputs();
        testProductAttributesWithoutOptionIdsProduceNothing();
        testInvalidProductAttributeTemplateIdIsRejected();
        testCategoryBreadcrumbBuildsProducerAndScalarOutputs();
        testEnqueuePrePipelineRegistersAuxiliaryQueriesInTheGraph();
        testCategoryRowsAreProjectedPerCategoryThroughTheGraph();
        testAuxiliaryProducerFailureFailsUnemittedOutputs();
        testPreparedAuxiliaryQueriesCountTowardTheMaterializationLimit();
    } catch (const std::exception &exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }

    std::cout << "M2EnergeticScheduler pre-pipeline tests passed\n";
    return EXIT_SUCCESS;
}
