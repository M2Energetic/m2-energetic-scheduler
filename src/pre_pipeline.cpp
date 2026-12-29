#include "pre_pipeline.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

namespace m2energetic {
namespace detail {
namespace {

const std::string productAttributesHtmlBlockCompositeSqlTemplate =
    "SELECT `main_table`.*, `tdv`.`value` AS `default_value`, `tsv`.`value` AS `store_default_value`, "
    "IF(tsv.value_id > 0, tsv.value, tdv.value) AS `value` FROM `{{{table_prefix}}}eav_attribute_option` AS `main_table`"
    " INNER JOIN `{{{table_prefix}}}eav_attribute_option_value` AS `tdv` ON tdv.option_id = main_table.option_id"
    " LEFT JOIN `{{{table_prefix}}}eav_attribute_option_value` AS `tsv` ON tsv.option_id = main_table.option_id"
    " AND tsv.store_id = '{{{store_id}}}' WHERE (`main_table`.`attribute_id` IN ({{{attribute_ids}}}))"
    " AND (`main_table`.`option_id` IN({{{option_ids}}})) AND (tdv.store_id = 0)"
    " ORDER BY main_table.sort_order ASC, `value` ASC -- initiator: M2Energetic scheduler";

const std::map<long, std::string> productAttributeSqlTemplates = {
    {1,
        "SELECT `main_table`.*, `tdv`.`value` AS `default_value`, `tsv`.`value` AS `store_default_value`, "
        "IF(tsv.value_id > 0, tsv.value, tdv.value) AS `value` FROM `{{{table_prefix}}}eav_attribute_option` AS `main_table`"
        " INNER JOIN `{{{table_prefix}}}eav_attribute_option_value` AS `tdv` ON tdv.option_id = main_table.option_id"
        " LEFT JOIN `{{{table_prefix}}}eav_attribute_option_value` AS `tsv` ON tsv.option_id = main_table.option_id"
        " AND tsv.store_id = '{{{store_id}}}' WHERE (`main_table`.`attribute_id` = '{{{attribute_id}}}')"
        " AND (`main_table`.`option_id` IN({{{option_ids}}})) AND (tdv.store_id = 0)"
        " ORDER BY main_table.sort_order ASC, `value` ASC"},
    {2,
        "SELECT `main_table`.*, `tdv`.`value` AS `default_value`, `tsv`.`value` AS `store_default_value`, "
        "IF(tsv.value_id > 0, tsv.value, tdv.value) AS `value` FROM `{{{table_prefix}}}eav_attribute_option` AS `main_table`"
        " INNER JOIN `{{{table_prefix}}}eav_attribute_option_value` AS `tdv` ON tdv.option_id = main_table.option_id"
        " LEFT JOIN `{{{table_prefix}}}eav_attribute_option_value` AS `tsv` ON tsv.option_id = main_table.option_id"
        " AND tsv.store_id = '{{{store_id}}}' WHERE (`main_table`.`attribute_id` = '{{{attribute_id}}}')"
        " AND (`main_table`.`option_id` IN({{{option_ids}}})) AND (tdv.store_id = 0)"
        " ORDER BY main_table.sort_order ASC, value ASC"},
};

const std::string categoriesBreadcrumbHtmlBlockCompositeSqlTemplate =
    "SELECT `{{{table_prefix}}}url_rewrite`.* FROM `{{{table_prefix}}}url_rewrite`"
    " WHERE (`entity_id` IN ({{{category_ids}}})) AND (`entity_type` IN ('category'))"
    " AND (`store_id` IN ({{{store_id}}}))";

const std::map<long, std::string> categoriesBreadcrumbSqlTemplates = {
    {1,
        "SELECT `{{{table_prefix}}}url_rewrite`.* FROM `{{{table_prefix}}}url_rewrite`"
        " WHERE (`entity_id` IN ('{{{category_id}}}')) AND (`entity_type` IN ('category'))"
        " AND (`store_id` IN ({{{store_id}}}))"},
    {2,
        "SELECT `{{{table_prefix}}}url_rewrite`.* FROM `{{{table_prefix}}}url_rewrite`"
        " WHERE (`entity_id` IN ('{{{category_id}}}')) AND (`entity_type` IN ('category'))"
        " AND (`store_id` IN ({{{store_id}}})) AND (`redirect_type` IN (0))"},
};

std::string renderTemplate(
    std::string text,
    const std::map<std::string, std::string> &values)
{
    for (const auto &entry : values) {
        const std::string token = "{{{" + entry.first + "}}}";
        std::size_t offset = 0;
        while ((offset = text.find(token, offset)) != std::string::npos) {
            text.replace(offset, token.size(), entry.second);
            offset += entry.second.size();
        }
    }
    if (text.find("{{{") != std::string::npos) {
        throw std::runtime_error("pre-pipeline SQL template contains an unresolved value");
    }
    return text;
}

std::string quoteSqlValue(const std::string &value)
{
    std::string result = "'";
    result.reserve(value.size() + 2);
    for (char character : value) {
        result.push_back(character);
        if (character == '\'') {
            result.push_back('\'');
        }
    }
    result.push_back('\'');
    return result;
}

std::string sqlStringList(const std::vector<std::string> &values)
{
    std::string result;
    for (const std::string &value : values) {
        if (!result.empty()) {
            result += ", ";
        }
        result += quoteSqlValue(value);
    }
    return result;
}

std::vector<std::string> sortedUniqueNonEmpty(const std::vector<std::string> &values)
{
    std::set<std::string> unique;
    for (const std::string &value : values) {
        if (!value.empty()) {
            unique.insert(value);
        }
    }
    return std::vector<std::string>(unique.begin(), unique.end());
}

std::vector<std::string> productAttributeOptionIds(const std::vector<std::string> &values)
{
    std::vector<std::string> result = sortedUniqueNonEmpty(values);
    if (result.empty() && !values.empty()) {
        result.emplace_back();
    }
    return result;
}

std::vector<std::string> productAttributeTables(const std::string &tablePrefix)
{
    return {
        tablePrefix + "eav_attribute_option",
        tablePrefix + "eav_attribute_option_value",
    };
}

CompiledQuery syntheticOutputQuery(
    const std::string &sqlTemplate,
    const std::string &sql,
    const std::vector<std::string> &allColumns,
    const std::vector<std::string> &allTables)
{
    CompiledQuery query;
    query.index = -1;
    query.sqlTemplate = sqlTemplate;
    query.diagnosticSqlTemplate = sqlTemplate;
    query.auxiliarySql = sql;
    query.auxiliary = true;
    query.resultType = "fetchAll";
    query.allColumns = allColumns;
    query.allTables = allTables;
    return query;
}

void appendProductAttributesPlan(
    PrePipelinePlan &plan,
    const CompiledSchedule &schedule,
    const CurrentProductData &currentProduct,
    const std::string &tablePrefix,
    long storeId)
{
    if (!schedule.hasProductAttributesHtmlBlock) {
        return;
    }
    const auto sqlTemplate = productAttributeSqlTemplates.find(schedule.productAttributesHtmlBlockSqlTemplateId);
    if (sqlTemplate == productAttributeSqlTemplates.end()) {
        throw std::runtime_error("invalid product attributes html block sql template id: "
            + std::to_string(schedule.productAttributesHtmlBlockSqlTemplateId));
    }

    bool hasOptionIds = false;
    for (const auto &attribute : currentProduct.attributeOptionIds) {
        if (std::any_of(attribute.second.begin(), attribute.second.end(), [](const std::string &optionId) {
                return !optionId.empty();
            })) {
            hasOptionIds = true;
            break;
        }
    }
    if (!hasOptionIds) {
        return;
    }

    PrePipelineAuxiliary auxiliary;
    const std::vector<std::string> allTables = productAttributeTables(tablePrefix);
    std::vector<std::string> attributeIds;
    std::vector<std::string> allOptionIds;

    for (const auto &attribute : currentProduct.attributeOptionIds) {
        const std::vector<std::string> optionIds = productAttributeOptionIds(attribute.second);
        if (optionIds.empty()) {
            continue;
        }
        const std::string sql = renderTemplate(
            sqlTemplate->second,
            {
                {"table_prefix", tablePrefix},
                {"store_id", std::to_string(storeId)},
                {"attribute_id", attribute.first},
                {"option_ids", sqlStringList(optionIds)},
            });
        PrePipelineOutput output;
        output.query = syntheticOutputQuery(sqlTemplate->second, sql, {"option_id"}, allTables);
        output.partitionColumn = "attribute_id";
        output.partitionValue = attribute.first;
        auxiliary.outputs.push_back(std::move(output));
        attributeIds.push_back(attribute.first);
        for (const std::string &optionId : optionIds) {
            if (!optionId.empty()) {
                allOptionIds.push_back(optionId);
            }
        }
    }

    allOptionIds = sortedUniqueNonEmpty(allOptionIds);
    if (auxiliary.outputs.empty() || allOptionIds.empty()) {
        return;
    }

    auxiliary.producer = syntheticOutputQuery(
        productAttributesHtmlBlockCompositeSqlTemplate,
        renderTemplate(
            productAttributesHtmlBlockCompositeSqlTemplate,
            {
                {"table_prefix", tablePrefix},
                {"store_id", std::to_string(storeId)},
                {"attribute_ids", sqlStringList(attributeIds)},
                {"option_ids", sqlStringList(allOptionIds)},
            }),
        {"option_id"},
        allTables);
    auxiliary.producer.skipPartCache = true;
    plan.queries.push_back(std::move(auxiliary));
}

void appendCategoriesBreadcrumbPlan(
    PrePipelinePlan &plan,
    const CompiledSchedule &schedule,
    const CurrentProductData &currentProduct,
    const std::string &tablePrefix,
    long storeId)
{
    if (!schedule.hasCategoriesBreadcrumbHtmlBlock) {
        return;
    }
    const auto sqlTemplate = categoriesBreadcrumbSqlTemplates.find(schedule.categoriesBreadcrumbHtmlBlockSqlTemplateId);
    if (sqlTemplate == categoriesBreadcrumbSqlTemplates.end()) {
        throw std::runtime_error("invalid categories breadcrumb html block sql template id: "
            + std::to_string(schedule.categoriesBreadcrumbHtmlBlockSqlTemplateId));
    }

    std::set<std::string> categoryIds;
    for (const auto &category : currentProduct.categoriesPaths) {
        for (const std::string &categoryId : category.second) {
            if (!categoryId.empty()) {
                categoryIds.insert(categoryId);
            }
        }
    }
    if (categoryIds.empty()) {
        return;
    }

    PrePipelineAuxiliary auxiliary;
    const std::vector<std::string> allTables = {tablePrefix + "url_rewrite"};
    const std::vector<std::string> sortedCategoryIds(categoryIds.begin(), categoryIds.end());
    for (const std::string &categoryId : sortedCategoryIds) {
        PrePipelineOutput output;
        output.query = syntheticOutputQuery(
            sqlTemplate->second,
            renderTemplate(
                sqlTemplate->second,
                {
                    {"table_prefix", tablePrefix},
                    {"store_id", std::to_string(storeId)},
                    {"category_id", categoryId},
                }),
            {"entity_id"},
            allTables);
        output.partitionColumn = "entity_id";
        output.partitionValue = categoryId;
        auxiliary.outputs.push_back(std::move(output));
    }
    auxiliary.producer = syntheticOutputQuery(
        categoriesBreadcrumbHtmlBlockCompositeSqlTemplate,
        renderTemplate(
            categoriesBreadcrumbHtmlBlockCompositeSqlTemplate,
            {
                {"table_prefix", tablePrefix},
                {"store_id", std::to_string(storeId)},
                {"category_ids", sqlStringList(sortedCategoryIds)},
            }),
        {"entity_id"},
        allTables);
    auxiliary.producer.skipPartCache = true;
    plan.queries.push_back(std::move(auxiliary));
}

std::string rowValueText(const std::optional<std::string> &value)
{
    return value.has_value() ? *value : "<nil>";
}

std::vector<AuxiliaryQueryResult> partitionRows(
    const std::vector<PrePipelineOutput> &outputs,
    const std::string &partitionColumn,
    const MainQueryRows &rows)
{
    std::map<std::string, std::vector<std::vector<std::optional<std::string>>>> rowsByPartition;
    const auto partition = std::find(rows.columns.begin(), rows.columns.end(), partitionColumn);
    if (partition != rows.columns.end()) {
        const std::size_t partitionIndex = static_cast<std::size_t>(
            std::distance(rows.columns.begin(), partition));
        for (const auto &row : rows.rows) {
            if (partitionIndex >= row.size()) {
                continue;
            }
            rowsByPartition[rowValueText(row[partitionIndex])].push_back(row);
        }
    }

    std::vector<AuxiliaryQueryResult> results;
    results.reserve(outputs.size());
    for (const PrePipelineOutput &output : outputs) {
        AuxiliaryQueryResult result;
        result.index = output.query.index;
        result.columns = rows.columns;
        result.rows.columns = rows.columns;
        const auto found = rowsByPartition.find(output.partitionValue);
        if (found != rowsByPartition.end()) {
            result.rows.rows = found->second;
        }
        results.push_back(std::move(result));
    }
    return results;
}

} // namespace

std::size_t PrePipelinePlan::materializedQueryCount() const
{
    std::size_t count = 0;
    for (const PrePipelineAuxiliary &query : queries) {
        count += 1 + query.outputs.size();
    }
    return count;
}

PrePipelinePlan buildPrePipelinePlan(
    const CompiledSchedule &schedule,
    const CurrentProductData &currentProduct,
    const std::string &tablePrefix,
    long storeId)
{
    PrePipelinePlan plan;
    appendProductAttributesPlan(plan, schedule, currentProduct, tablePrefix, storeId);
    appendCategoriesBreadcrumbPlan(plan, schedule, currentProduct, tablePrefix, storeId);
    return plan;
}

std::size_t enqueuePrePipeline(
    PrePipelinePlan &plan,
    QueryGraphExecution &execution)
{
    std::size_t enqueued = 0;
    for (PrePipelineAuxiliary &auxiliary : plan.queries) {
        for (PrePipelineOutput &output : auxiliary.outputs) {
            output.query.index = execution.prepareAuxiliary(output.query);
        }
        const std::vector<PrePipelineOutput> outputs = auxiliary.outputs;
        const std::string partitionColumn = outputs.empty() ? std::string() : outputs.front().partitionColumn;
        const long producerIndex = execution.prepareAuxiliary(
            auxiliary.producer,
            [outputs, partitionColumn](const MainQueryRows &rows, const std::string &) {
                return partitionRows(outputs, partitionColumn, rows);
            });
        execution.enqueueAuxiliary(producerIndex);
        ++enqueued;
    }
    return enqueued;
}

QueryGraphResult summarizePrePipeline(const QueryGraphResult &combined)
{
    QueryGraphResult auxiliary;
    auxiliary.materializedQueries = combined.materializedQueries;
    std::vector<QueryDiagnostic> diagnostics;
    for (const QueryDiagnostic &diagnostic : combined.diagnostics) {
        if (diagnostic.auxiliary) {
            diagnostics.push_back(diagnostic);
        }
    }
    std::stable_sort(diagnostics.begin(), diagnostics.end(),
        [](const QueryDiagnostic &first, const QueryDiagnostic &second) {
            return first.index < second.index;
        });
    for (const QueryDiagnostic &diagnostic : diagnostics) {
        auxiliary.diagnostics.push_back(diagnostic);
        if (diagnostic.wasExecuted) {
            ++auxiliary.executedQueries;
        }
        if (diagnostic.state == "failed") {
            ++auxiliary.failedQueries;
        }
        if ((diagnostic.state == "succeeded" || diagnostic.state == "succeeded_empty")
            && !diagnostic.cacheId.empty()) {
            const auto cached = combined.resultsByCacheId.find(diagnostic.cacheId);
            if (cached != combined.resultsByCacheId.end()) {
                auxiliary.resultsByCacheId.emplace(diagnostic.cacheId, cached->second);
                if (auxiliary.cacheIdSample.empty()) {
                    auxiliary.cacheIdSample = diagnostic.cacheId;
                    auxiliary.cacheSqlSample = diagnostic.sql;
                }
            }
        }
    }
    auxiliary.failureMessages = combined.failureMessages;
    return auxiliary;
}

} // namespace detail
} // namespace m2energetic
