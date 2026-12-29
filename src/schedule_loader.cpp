#include "schedule_loader.hpp"

#include "schedule_validation.hpp"
#include "schedule_selector.hpp"
#include "sql_template.hpp"
#include "text.hpp"
#include "value_access.hpp"
#include "toml_config.hpp"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace m2energetic {
namespace detail {

bool validBindName(const std::string &name)
{
    if (name.empty()) {
        return false;
    }

    const auto valid = [](unsigned char value) {
        return (value >= 'a' && value <= 'z')
            || (value >= 'A' && value <= 'Z')
            || (value >= '0' && value <= '9')
            || value == '_' || value == '$' || value >= 0x80;
    };

    return std::all_of(name.begin(), name.end(), valid);
}

std::string fileExtension(const fs::path &path)
{
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char value) {
        return static_cast<char>(std::tolower(value));
    });
    return extension;
}

std::vector<CompiledConcept> parseConcepts(const YamlNode *value, const std::string &schedulePath)
{
    if (value == nullptr) {
        return {};
    }
    if (value->type != YamlNode::Type::Sequence) {
        throw std::runtime_error(schedulePath + ": concepts must be an array");
    }

    std::vector<CompiledConcept> concepts;
    for (const YamlNode &entry : value->sequence) {
        if (entry.type != YamlNode::Type::Mapping) {
            throw std::runtime_error(schedulePath + ": concept entry must be a map");
        }
        CompiledConcept concept;
        concept.tableName = yamlString(yamlField(&entry, "table_name"), "concepts.table_name");
        concept.columnName = yamlString(yamlField(&entry, "column_name"), "concepts.column_name");
        concept.sqlTemplate = yamlString(yamlField(&entry, "sql_template"), "concepts.sql_template");
        concept.bindVariables = yamlStringList(yamlField(&entry, "bind_variables"), "concepts.bind_variables");
        concept.resultType = yamlOptionalString(&entry, "result_type", "single");
        if (concept.resultType != "single" && concept.resultType != "multiple") {
            throw std::runtime_error(schedulePath + ": unsupported concept result_type " + concept.resultType);
        }
        concepts.push_back(std::move(concept));
    }
    return concepts;
}

void normalizeScheduleQueries(CompiledSchedule &schedule, const YamlNode *periods)
{
    if (periods == nullptr) {
        return;
    }
    if (periods->type != YamlNode::Type::Sequence) {
        throw std::runtime_error(schedule.path + ": queries_periods_templates must be an array");
    }

    std::map<long, std::size_t> positions;
    for (std::size_t position = 0; position < schedule.queries.size(); ++position) {
        const long index = schedule.queries[position].index;
        if (!positions.emplace(index, position).second) {
            throw std::runtime_error(schedule.path + ": duplicate query index " + std::to_string(index));
        }
    }

    std::map<long, std::size_t> owners;
    std::set<long> explicitDrivers;
    for (const CompiledQuery &query : schedule.queries) {
        for (long driver : query.iteratorContextDriverIndexes) {
            explicitDrivers.insert(driver);
        }
    }

    for (const YamlNode &period : periods->sequence) {
        if (period.type != YamlNode::Type::Mapping) {
            throw std::runtime_error(schedule.path + ": period entry must be a map");
        }
        const long driver = yamlInteger(yamlField(&period, "driver_index"), "period driver_index");
        if (positions.find(driver) == positions.end()) {
            throw std::runtime_error(schedule.path + ": period driver does not exist: " + std::to_string(driver));
        }
        const std::vector<long> members = yamlIntegerList(yamlField(&period, "indexes"), "period indexes");
        for (long member : members) {
            if (positions.find(member) == positions.end()) {
                throw std::runtime_error(schedule.path + ": period member does not exist: " + std::to_string(member));
            }
            if (owners.find(member) != owners.end()) {
                throw std::runtime_error(schedule.path + ": period member is owned by multiple periods: " + std::to_string(member));
            }
            if (!schedule.queries[positions.at(member)].iteratorContextDriverIndexes.empty()) {
                throw std::runtime_error(schedule.path + ": period member has a native context path: " + std::to_string(member));
            }
            if (explicitDrivers.find(member) != explicitDrivers.end()) {
                throw std::runtime_error(schedule.path + ": period member is used as an explicit context driver: " + std::to_string(member));
            }
            owners.emplace(member, owners.size());
        }
    }

    for (const YamlNode &period : periods->sequence) {
        if (period.type != YamlNode::Type::Mapping) {
            throw std::runtime_error(schedule.path + ": period entry must be a map");
        }
        const long driver = yamlInteger(yamlField(&period, "driver_index"), "period driver_index");
        if (owners.find(driver) != owners.end()) {
            throw std::runtime_error(schedule.path + ": period driver is also a period member: " + std::to_string(driver));
        }
        const std::vector<long> members = yamlIntegerList(yamlField(&period, "indexes"), "period indexes");
        std::set<long> memberSet(members.begin(), members.end());
        for (long member : members) {
            CompiledQuery &query = schedule.queries.at(positions.at(member));
            bool expanded = false;
            for (long parent : query.parentIndexes) {
                if (parent == driver || memberSet.find(parent) != memberSet.end()) {
                    expanded = true;
                    break;
                }
            }
            if (!expanded) {
                continue;
            }
            query.iteratorContextDriverIndexes = {driver};
            for (Placeholder &placeholder : query.placeholders) {
                if (placeholder.type != "driver") {
                    continue;
                }
                if (placeholder.index != driver) {
                    throw std::runtime_error(schedule.path + ": driver placeholder source does not match period driver");
                }
                placeholder.type = "iterator_row";
                placeholder.depth = 0;
            }
            for (CompiledBind &bind : query.binds) {
                if (bind.type == "driver") {
                    bind.type = "iterator_row";
                }
            }
        }
    }
}

CompiledQuery compileQuery(const YamlNode *source, const std::string &schedulePath)
{
    if (source == nullptr || source->type != YamlNode::Type::Mapping) {
        throw std::runtime_error(schedulePath + ": query entry must be a map");
    }

    CompiledQuery query;
    query.index = yamlInteger(yamlField(source, "index"), schedulePath + ": query index");
    query.inputIndex = yamlOptionalInteger(source, "input_index", 0, "query");
    if (query.index < 0) {
        throw std::runtime_error(schedulePath + ": query index must not be negative");
    }
    query.sqlTemplate = yamlString(yamlField(source, "sql_template"), schedulePath + ": query SQL template");
    query.resultType = yamlOptionalString(source, "result_type", "fetchAll");
    query.htmlBlock = yamlOptionalString(source, "html_block", "");
    query.allTables = yamlStringList(yamlField(source, "all_tables"), "all_tables");
    query.allColumns = yamlStringList(yamlField(source, "all_columns"), "all_columns");
    if (query.resultType != "fetchAll" && query.resultType != "fetchRow"
        && query.resultType != "fetchAssoc" && query.resultType != "fetchCol"
        && query.resultType != "fetchPairs" && query.resultType != "fetchOne") {
        throw std::runtime_error(schedulePath + ": query " + std::to_string(query.index)
            + ": unsupported result_type " + query.resultType);
    }
    const std::size_t requiredColumns = query.resultType == "fetchCol" || query.resultType == "fetchOne"
        ? 1
        : (query.resultType == "fetchPairs" ? 2 : 0);
    if (query.allColumns.size() < requiredColumns) {
        throw std::runtime_error(schedulePath + ": query " + std::to_string(query.index)
            + ": result_type requires more all_columns entries");
    }
    query.parentIndexes = yamlIntegerList(yamlField(source, "parent_indexes"), schedulePath + ": parent_indexes");
    query.iteratorContextDriverIndexes = yamlIntegerList(
        yamlField(source, "iterator_context_driver_indexes"), schedulePath + ": iterator_context_driver_indexes");

    const auto placeholderLookup = parsePlaceholders(
        yamlField(source, "placeholders"), query.placeholders, query.index);
    const YamlNode *bindTemplate = yamlField(source, "bind_template");
    if (bindTemplate == nullptr || bindTemplate->type != YamlNode::Type::Mapping) {
        throw std::runtime_error(schedulePath + ": query " + std::to_string(query.index) + ": bind_template must be a map");
    }

    std::set<std::string> bindNames;
    for (const auto &bindEntry : bindTemplate->mapping) {
        const std::string &bindName = bindEntry.first;
        const YamlNode &bindData = bindEntry.second;
        CompiledBind bind;
        bind.name = bindName;
        if (!validBindName(bind.name)) {
            throw std::runtime_error(schedulePath + ": query " + std::to_string(query.index)
                + ": invalid bind name " + bind.name);
        }
        if (bindData.type != YamlNode::Type::Mapping) {
            throw std::runtime_error(schedulePath + ": bind " + bind.name + " must be a map");
        }
        bind.type = yamlString(yamlField(&bindData, "type"), "bind type");
        const YamlNode *bindValue = yamlField(&bindData, "value");
        if (bind.type == "constant") {
            if (bindValue == nullptr) {
                throw std::runtime_error(schedulePath + ": constant bind " + bind.name + " has no value");
            }
            bind.constantType = yamlScalarType(bindValue);
            bind.constantValue = yamlScalarText(bindValue);
            if (bind.constantType == "unsupported" || bind.constantType == "array") {
                throw std::runtime_error(schedulePath + ": constant bind " + bind.name + " has unsupported value type");
            }
        } else {
            bind.token = yamlString(bindValue, "bind value");
            const auto descriptor = placeholderLookup.find(bind.token);
            if (descriptor == placeholderLookup.end()) {
                throw std::runtime_error(schedulePath + ": bind " + bind.name + " references missing placeholder " + bind.token);
            }
            if (descriptor->second.type != bind.type) {
                throw std::runtime_error(schedulePath + ": bind " + bind.name + " type does not match its placeholder");
            }
        }
        bindNames.insert(bind.name);
        query.binds.push_back(std::move(bind));
    }

    scanSqlRange(query.sqlTemplate, 0, query.sqlTemplate.size(), false,
        placeholderLookup, bindNames, query.tokens, query.index);
    return query;
}

void validatePeriods(const YamlNode *periods, const CompiledSchedule &schedule)
{
    if (periods == nullptr) {
        return;
    }
    if (periods->type != YamlNode::Type::Sequence) {
        throw std::runtime_error(schedule.path + ": queries_periods_templates must be an array");
    }

    std::set<long> indexes;
    for (const CompiledQuery &query : schedule.queries) {
        indexes.insert(query.index);
    }

    for (const YamlNode &period : periods->sequence) {
        if (period.type != YamlNode::Type::Mapping) {
            throw std::runtime_error(schedule.path + ": period entry must be a map");
        }
        const long driver = yamlInteger(yamlField(&period, "driver_index"), "period driver_index");
        if (indexes.find(driver) == indexes.end()) {
            throw std::runtime_error(schedule.path + ": period references missing driver " + std::to_string(driver));
        }
        const std::vector<long> members = yamlIntegerList(yamlField(&period, "indexes"), "period indexes");
        for (long member : members) {
            if (indexes.find(member) == indexes.end()) {
                throw std::runtime_error(schedule.path + ": period references missing query " + std::to_string(member));
            }
        }
    }
}

CompiledSchedule compileSchedule(const fs::path &path)
{
    const YamlNode document = parseYamlFile(path.string());

    CompiledSchedule schedule;
    schedule.path = path.string();
    const YamlNode *requestAttributes = yamlField(&document, "request_attributes");
    schedule.fullActionName = yamlString(yamlField(requestAttributes, "full_action_name"), "request_attributes.full_action_name");
    schedule.productType = yamlString(yamlField(requestAttributes, "product_type"), "request_attributes.product_type");
    schedule.isGuest = yamlBoolean(yamlField(requestAttributes, "is_guest"), "request_attributes.is_guest");
    schedule.isColdRequest = yamlBoolean(yamlField(requestAttributes, "is_cold_request"), "request_attributes.is_cold_request");
    const YamlNode *systemConfig = yamlField(&document, "system_config");
    const YamlNode *magentoMetadata = yamlField(systemConfig, "magento_metadata");
    schedule.isHyva = yamlBoolean(yamlField(magentoMetadata, "is_hyva"), "system_config.magento_metadata.is_hyva");

    const YamlNode *attributes = yamlField(&document, "queries_attributes");
    const YamlNode *hasProductAttributes = yamlField(attributes, "has_product_attributes_html_block");
    const YamlNode *hasCategoriesBreadcrumb = yamlField(attributes, "has_categories_breadcrumb_html_block");
    if (hasProductAttributes != nullptr) {
        schedule.hasProductAttributesHtmlBlock = yamlBoolean(
            hasProductAttributes, "queries_attributes.has_product_attributes_html_block");
    }
    if (hasCategoriesBreadcrumb != nullptr) {
        schedule.hasCategoriesBreadcrumbHtmlBlock = yamlBoolean(
            hasCategoriesBreadcrumb, "queries_attributes.has_categories_breadcrumb_html_block");
    }
    const YamlNode *productTemplateId = yamlField(attributes, "product_attributes_html_block_sql_template_id");
    if (productTemplateId != nullptr && productTemplateId->type != YamlNode::Type::Null) {
        schedule.hasProductAttributesHtmlBlockValue = true;
        schedule.productAttributesHtmlBlockSqlTemplateId = yamlInteger(
            productTemplateId, "queries_attributes.product_attributes_html_block_sql_template_id");
    }
    const YamlNode *breadcrumbTemplateId = yamlField(attributes, "categories_breadcrumb_html_block_sql_template_id");
    if (breadcrumbTemplateId != nullptr && breadcrumbTemplateId->type != YamlNode::Type::Null) {
        schedule.hasCategoriesBreadcrumbHtmlBlockValue = true;
        schedule.categoriesBreadcrumbHtmlBlockSqlTemplateId = yamlInteger(
            breadcrumbTemplateId, "queries_attributes.categories_breadcrumb_html_block_sql_template_id");
    }

    schedule.concepts = parseConcepts(yamlField(&document, "concepts"), schedule.path);
    schedule.inputs = yamlMetadataValueMap(yamlField(&document, "inputs"), "inputs");

    const YamlNode *queries = yamlField(&document, "queries");
    if (queries == nullptr || queries->type != YamlNode::Type::Sequence || queries->sequence.empty()) {
        throw std::runtime_error(schedule.path + ": queries must be a nonempty array");
    }
    schedule.queries.reserve(queries->sequence.size());
    for (const YamlNode &querySource : queries->sequence) {
        schedule.queries.push_back(compileQuery(&querySource, schedule.path));
    }

    normalizeScheduleQueries(schedule, yamlField(&document, "queries_periods_templates"));
    validateScheduleGraph(schedule);
    validatePeriods(yamlField(&document, "queries_periods_templates"), schedule);
    return schedule;
}

std::vector<fs::path> discoverScheduleFiles(const fs::path &directory, bool required)
{
    std::error_code error;
    if (!fs::exists(directory, error)) {
        if (required) {
            throw std::runtime_error("schedule directory does not exist: " + directory.string());
        }
        return {};
    }
    if (error || !fs::is_directory(directory, error)) {
        throw std::runtime_error("schedule path is not a readable directory: " + directory.string());
    }

    std::vector<fs::path> files;
    fs::recursive_directory_iterator iterator(
        directory,
        fs::directory_options::skip_permission_denied,
        error
    );
    const fs::recursive_directory_iterator end;
    while (iterator != end) {
        if (error) {
            throw std::runtime_error("failed to discover schedules below " + directory.string());
        }
        if (iterator->is_regular_file(error)) {
            const std::string extension = fileExtension(iterator->path());
            if (extension == ".yaml" || extension == ".yml") {
                files.push_back(iterator->path());
            }
        }
        iterator.increment(error);
    }
    if (error) {
        throw std::runtime_error("failed to discover schedules below " + directory.string());
    }
    std::sort(files.begin(), files.end());
    return files;
}

ScheduleSnapshot loadSchedules(const std::string &root)
{
    ScheduleSnapshot snapshot;
    snapshot.root = root;
    loadTomlSettings(fs::path(root) / "var" / "energetic" / "scheduler" / "config.toml", snapshot);

    const fs::path varPath = fs::path(root) / "var" / "energetic";
    const fs::path schedulesRoot = varPath / "schedules";
    const fs::path variationsRoot = varPath / "schedules_variations";
    std::error_code directoryError;
    if (!fs::exists(schedulesRoot, directoryError)) {
        fs::create_directories(schedulesRoot, directoryError);
    }
    std::vector<fs::path> scheduleFiles = discoverScheduleFiles(schedulesRoot, false);
    std::vector<fs::path> variationFiles = discoverScheduleFiles(variationsRoot, false);
    scheduleFiles.insert(scheduleFiles.end(), variationFiles.begin(), variationFiles.end());
    std::sort(scheduleFiles.begin(), scheduleFiles.end());
    if (scheduleFiles.empty()) {
        throw std::runtime_error("no schedule YAML files found below " + (varPath / "schedules").string());
    }

    snapshot.schedules.reserve(scheduleFiles.size());
    std::set<std::string> seenScheduleKeys;
    for (const fs::path &path : scheduleFiles) {
        CompiledSchedule schedule = compileSchedule(path);
        assignScheduleIdentity(schedule, path.string(), schedulesRoot.string(), variationsRoot.string());
        const std::string key = schedule.variation + "|" + schedule.scheduleName + "|"
            + schedule.fullActionName + "|" + schedule.productType + "|"
            + (schedule.isGuest ? "guest" : "customer") + "|"
            + (schedule.isColdRequest ? "cold" : "warm") + "|"
            + (schedule.isHyva ? "hyva" : "luma");
        if (!seenScheduleKeys.insert(key).second) {
            throw std::runtime_error("duplicate schedule key " + key + " from " + schedule.path);
        }
        snapshot.queryCount += schedule.queries.size();
        snapshot.schedules.push_back(std::move(schedule));
    }
    return snapshot;
}

} // namespace detail
} // namespace m2energetic
