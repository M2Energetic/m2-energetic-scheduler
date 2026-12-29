#include "auto_products.hpp"

#include "hash.hpp"
#include "log.hpp"
#include "schema_type.hpp"
#include "json.hpp"
#include "text.hpp"
#include "value_access.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <regex>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <chrono>
#include <unistd.h>

namespace m2energetic {
namespace detail {

long long autoProductSeedScore(std::optional<long long> seed, long long productId)
{
    if (!seed.has_value()) return 0;
    const std::string digest = sha256Hex(std::to_string(*seed) + "#" + std::to_string(productId));
    long long value = 0;
    for (std::size_t index = 0; index < 14; ++index) {
        const char character = digest[index];
        value <<= 4;
        if (character >= '0' && character <= '9') {
            value += character - '0';
        } else if (character >= 'a' && character <= 'f') {
            value += character - 'a' + 10;
        } else if (character >= 'A' && character <= 'F') {
            value += character - 'A' + 10;
        }
    }
    return value;
}

namespace {

using mysql::MysqlExecutor;
using mysql::QueryResult;

constexpr int MaxAutoProductsLimit = 10;
constexpr int DefaultAutoProductsMaxLinkLoss = 3;
constexpr int MinSeededLinkPercent = 70;
constexpr int MinSingleProductSeedCandidates = 8;
constexpr int AutoProductGreedyStarts = 12;
constexpr std::size_t AutoProductInsertBatchSize = 5000;
constexpr int AutoProductSeedScoreHexLength = 14;
constexpr int LinkTypeRelated = 1;
constexpr int LinkTypeUpsell = 4;
constexpr int LinkTypeCrosssell = 5;
constexpr long long StatusEnabled = 1;
constexpr long long VisibilityCatalog = 2;
constexpr long long VisibilitySearch = 3;
constexpr long long VisibilityBoth = 4;
constexpr long long ReviewApproved = 1;

struct AutoProduct {
    long long id = 0;
    std::string sku;
    long long approvedReviewCount = 0;
    long long ratingVoteCount = 0;
    int reviewPriority = 0;
    long long relatedCount = 0;
    long long upsellCount = 0;
    long long crosssellCount = 0;
    int typeCount = 0;
    long long totalLinks = 0;
    long long score = 0;
    long long seedScore = 0;
    int overlapScore = 0;
};

struct AutoProductTotals {
    int reviewPriority = 0;
    int typeCount = 0;
    long long links = 0;
};

struct AutoProductConflictPair {
    long long productA = 0;
    long long productB = 0;
};

struct AutoProductBounds {
    int minimumInt = 0;
    int maximumInt = 0;
    long long maximumInt64 = 0;
};

struct AutoProductsProvider {
    const AutoProductsRequest &request;
    MysqlExecutor &executor;
    std::string schemaType;
    std::vector<AutoProduct> candidates;
    std::map<int, std::vector<int>> forwardConflicts;
    std::vector<AutoProduct> bestProducts;
    std::optional<long long> bestScore;
    std::optional<long long> bestSeedScore;
    std::optional<long long> bestLinkScore;
    std::optional<int> bestOverlapScore;
    int requestedCount = 0;
    int targetReviewPriority = 0;
    int targetTypeCount = 0;
    long long minimumLinkCount = 0;

    AutoProductsProvider(
        const AutoProductsRequest &valueRequest,
        MysqlExecutor &valueExecutor,
        std::string valueSchemaType)
        : request(valueRequest)
        , executor(valueExecutor)
        , schemaType(std::move(valueSchemaType))
        , requestedCount(valueRequest.limit)
    {
    }
};

std::string tableName(const std::string &prefix, const std::string &name)
{
    return "`" + prefix + name + "`";
}

std::string productIdentifierField(const std::string &)
{
    return "entity_id";
}

std::string productLinkField(const std::string &schemaType)
{
    std::string normalized = trim(schemaType);
    std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    if (normalized == "ee" || normalized == "b2b") {
        return "row_id";
    }
    return "entity_id";
}

std::string requiredString(const YamlNode *values, const char *key)
{
    const YamlNode *value = yamlField(values, key);
    if (value == nullptr || value->type == YamlNode::Type::Null) {
        throw std::runtime_error(std::string(key) + " required");
    }
    const std::string text = yamlString(value, key);
    if (trim(text).empty()) {
        throw std::runtime_error(std::string(key) + " must not be empty");
    }
    return text;
}

std::optional<std::string> optionalString(const YamlNode *values, const char *key)
{
    const YamlNode *value = yamlField(values, key);
    if (value == nullptr || value->type == YamlNode::Type::Null) {
        return std::nullopt;
    }
    return yamlString(value, key);
}

long long integerValue(const YamlNode *value, const char *label)
{
    if (value == nullptr || value->type == YamlNode::Type::Null) {
        throw std::runtime_error(std::string(label) + " must be an integer");
    }
    if (value->type == YamlNode::Type::Scalar && value->scalarKind == YamlNode::ScalarKind::String) {
        long long parsed = 0;
        const auto result = std::from_chars(value->value.data(), value->value.data() + value->value.size(), parsed);
        if (result.ec != std::errc() || result.ptr != value->value.data() + value->value.size()) {
            throw std::runtime_error(std::string(label) + " must be an integer");
        }
        return parsed;
    }
    return yamlInteger(value, label);
}

std::vector<long long> positiveIntList(const YamlNode *value, const char *label)
{
    if (value == nullptr || value->type != YamlNode::Type::Sequence) {
        throw std::runtime_error(std::string(label) + " must be an array");
    }
    std::set<long long> seen;
    std::vector<long long> result;
    for (const YamlNode &entry : value->sequence) {
        const long long parsed = integerValue(&entry, label);
        if (parsed <= 0) {
            throw std::runtime_error(std::string(label) + " values must be greater than 0");
        }
        if (seen.insert(parsed).second) {
            result.push_back(parsed);
        }
    }
    return result;
}

std::vector<long long> normalizeIds(std::vector<long long> values)
{
    values.erase(std::remove_if(values.begin(), values.end(), [](long long id) { return id <= 0; }), values.end());
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
    return values;
}

std::string placeholders(std::size_t count)
{
    std::string result;
    for (std::size_t index = 0; index < count; ++index) {
        if (index != 0) {
            result += ", ";
        }
        result.push_back('?');
    }
    return result;
}

std::string resolveSchemaTypeForRoot(
    const std::string &magentoRoot,
    const std::string &tablePrefix,
    MysqlExecutor &executor)
{
    return resolveMagentoSchemaType(magentoRoot, tablePrefix, executor);
}

long long valueAsInt(const std::optional<std::string> &value)
{
    if (!value.has_value() || value->empty()) {
        return 0;
    }
    long long result = 0;
    const auto parsed = std::from_chars(value->data(), value->data() + value->size(), result);
    return parsed.ec == std::errc() && parsed.ptr == value->data() + value->size() ? result : 0;
}

std::string intString(long long value)
{
    return std::to_string(value);
}

int reviewPriority(long long approvedReviewCount, long long ratingVoteCount)
{
    if (approvedReviewCount == 0) {
        return 0;
    }
    if (ratingVoteCount == 0) {
        return 1;
    }
    return 2;
}

int typeCount(long long relatedCount, long long upsellCount, long long crosssellCount)
{
    return (relatedCount > 0 ? 1 : 0) + (upsellCount > 0 ? 1 : 0) + (crosssellCount > 0 ? 1 : 0);
}


AutoProductTotals totals(const std::vector<AutoProduct> &products)
{
    AutoProductTotals result;
    for (const AutoProduct &product : products) {
        result.reviewPriority += product.reviewPriority;
        result.typeCount += product.typeCount;
        result.links += product.totalLinks;
    }
    return result;
}

std::vector<int> allRanks(int count)
{
    std::vector<int> result(static_cast<std::size_t>(count));
    std::iota(result.begin(), result.end(), 0);
    return result;
}

std::vector<int> appendRank(const std::vector<int> &ranks, int rank)
{
    std::vector<int> result = ranks;
    result.push_back(rank);
    return result;
}


std::vector<AutoProduct> filterForSeededSearch(
    const std::vector<AutoProduct> &products,
    int limit,
    int targetReviewPriority,
    int targetTypeCount,
    long long minimumLinkCount);

std::vector<int> topRanksByMetric(
    const std::vector<AutoProduct> &products,
    int limit,
    int metric)
{
    std::vector<int> ranks(products.size());
    std::iota(ranks.begin(), ranks.end(), 0);
    std::sort(ranks.begin(), ranks.end(), [&](int left, int right) {
        const AutoProduct &a = products[static_cast<std::size_t>(left)];
        const AutoProduct &b = products[static_cast<std::size_t>(right)];
        auto metricValue = [metric](const AutoProduct &product) -> long long {
            switch (metric) {
                case 0: return product.reviewPriority;
                case 1: return product.typeCount;
                default: return product.totalLinks;
            }
        };
        const long long leftValue = metricValue(a);
        const long long rightValue = metricValue(b);
        if (leftValue != rightValue) {
            return leftValue > rightValue;
        }
        return a.id < b.id;
    });
    if (static_cast<int>(ranks.size()) > limit) {
        ranks.resize(static_cast<std::size_t>(limit));
    }
    return ranks;
}

long long sumTopMetricExcluding(
    const std::vector<AutoProduct> &products,
    const std::vector<int> &topRanks,
    long long excludedId,
    int count,
    int metric)
{
    if (count < 1) {
        return 0;
    }
    long long result = 0;
    int taken = 0;
    for (int rank : topRanks) {
        const AutoProduct &product = products[static_cast<std::size_t>(rank)];
        if (product.id == excludedId) {
            continue;
        }
        switch (metric) {
            case 0: result += product.reviewPriority; break;
            case 1: result += product.typeCount; break;
            default: result += product.totalLinks; break;
        }
        if (++taken == count) {
            break;
        }
    }
    return result;
}

std::vector<AutoProduct> filterForSeededSearch(
    const std::vector<AutoProduct> &products,
    int limit,
    int targetReviewPriority,
    int targetTypeCount,
    long long minimumLinkCount)
{
    const std::vector<int> reviewTop = topRanksByMetric(products, limit, 0);
    const std::vector<int> typeTop = topRanksByMetric(products, limit, 1);
    const std::vector<int> linkTop = topRanksByMetric(products, limit, 2);
    std::vector<AutoProduct> result;
    for (const AutoProduct &product : products) {
        if (product.reviewPriority > targetReviewPriority || product.typeCount > targetTypeCount) {
            continue;
        }
        const long long reviewUpper = product.reviewPriority
            + sumTopMetricExcluding(products, reviewTop, product.id, limit - 1, 0);
        const long long typeUpper = product.typeCount
            + sumTopMetricExcluding(products, typeTop, product.id, limit - 1, 1);
        const long long linkUpper = product.totalLinks
            + sumTopMetricExcluding(products, linkTop, product.id, limit - 1, 2);
        if (reviewUpper < targetReviewPriority
            || typeUpper < targetTypeCount
            || linkUpper < minimumLinkCount) {
            continue;
        }
        result.push_back(product);
    }
    return result;
}

AutoProductBounds metricBounds(
    const std::vector<AutoProduct> &products,
    const std::vector<int> &available,
    int need,
    int metric)
{
    AutoProductBounds result;
    std::vector<long long> values;
    values.reserve(available.size());
    for (int rank : available) {
        const AutoProduct &product = products[static_cast<std::size_t>(rank)];
        switch (metric) {
            case 0: values.push_back(product.reviewPriority); break;
            case 1: values.push_back(product.typeCount); break;
            case 2: values.push_back(product.totalLinks); break;
            default: values.push_back(product.overlapScore); break;
        }
    }
    std::sort(values.begin(), values.end());
    if (metric == 2) {
        for (int index = static_cast<int>(values.size()) - need; index < static_cast<int>(values.size()); ++index) {
            if (index >= 0) {
                result.maximumInt64 += values[static_cast<std::size_t>(index)];
            }
        }
    } else {
        for (int index = 0; index < need; ++index) {
            if (index < static_cast<int>(values.size())) {
                result.minimumInt += static_cast<int>(values[static_cast<std::size_t>(index)]);
                result.maximumInt += static_cast<int>(values[values.size() - 1 - static_cast<std::size_t>(index)]);
            }
        }
    }
    return result;
}

void sortByScore(std::vector<AutoProduct> &products)
{
    std::sort(products.begin(), products.end(), [](const AutoProduct &left, const AutoProduct &right) {
        if (left.score != right.score) return left.score > right.score;
        if (left.seedScore != right.seedScore) return left.seedScore > right.seedScore;
        return left.id < right.id;
    });
}

void sortBySeededObjective(std::vector<AutoProduct> &products)
{
    std::sort(products.begin(), products.end(), [](const AutoProduct &left, const AutoProduct &right) {
        if (left.overlapScore != right.overlapScore) return left.overlapScore < right.overlapScore;
        if (left.seedScore != right.seedScore) return left.seedScore > right.seedScore;
        if (left.totalLinks != right.totalLinks) return left.totalLinks > right.totalLinks;
        return left.id < right.id;
    });
}

bool canConflict(const std::vector<AutoProduct> &products)
{
    for (const AutoProduct &product : products) {
        if (product.totalLinks > 0) return true;
    }
    return false;
}

std::vector<AutoProduct> removeUnableToBeatBest(
    const std::vector<AutoProduct> &products,
    int limit,
    const std::optional<long long> &bestScore,
    const std::optional<long long> &bestSeedScore)
{
    if (!bestScore.has_value()) {
        return products;
    }
    std::vector<AutoProduct> result;
    for (std::size_t rank = 0; rank < products.size(); ++rank) {
        long long upper = products[rank].score;
        long long seedUpper = products[rank].seedScore;
        int taken = 1;
        for (std::size_t other = 0; other < products.size() && taken < limit; ++other) {
            if (other == rank) continue;
            upper += products[other].score;
            seedUpper += products[other].seedScore;
            ++taken;
        }
        const bool better = !bestScore.has_value()
            || upper > *bestScore
            || (upper == *bestScore && seedUpper > bestSeedScore.value_or(0));
        if (taken == limit && better) {
            result.push_back(products[rank]);
        }
    }
    return result;
}

std::map<int, std::vector<int>> forwardConflictLists(
    const std::vector<AutoProduct> &products,
    const std::vector<AutoProductConflictPair> &pairs)
{
    std::map<long long, int> rankById;
    for (std::size_t rank = 0; rank < products.size(); ++rank) {
        rankById[products[rank].id] = static_cast<int>(rank);
    }
    std::map<int, std::vector<int>> result;
    for (const AutoProductConflictPair &pair : pairs) {
        const auto left = rankById.find(pair.productA);
        const auto right = rankById.find(pair.productB);
        if (left == rankById.end() || right == rankById.end()) continue;
        int rankA = left->second;
        int rankB = right->second;
        if (rankA > rankB) std::swap(rankA, rankB);
        result[rankA].push_back(rankB);
    }
    for (auto &entry : result) {
        std::sort(entry.second.begin(), entry.second.end());
        entry.second.erase(std::unique(entry.second.begin(), entry.second.end()), entry.second.end());
    }
    return result;
}

bool betterThanBest(
    const std::optional<long long> &bestScore,
    const std::optional<long long> &bestSeedScore,
    long long score,
    long long seedScoreValue)
{
    if (!bestScore.has_value()) return true;
    if (score != *bestScore) return score > *bestScore;
    return seedScoreValue > bestSeedScore.value_or(0);
}

void updateBest(
    AutoProductsProvider &provider,
    long long score,
    long long seedScoreValue,
    const std::vector<AutoProduct> &products)
{
    if (static_cast<int>(products.size()) != provider.requestedCount) {
        return;
    }
    if (!betterThanBest(provider.bestScore, provider.bestSeedScore, score, seedScoreValue)) {
        return;
    }
    provider.bestScore = score;
    provider.bestSeedScore = seedScoreValue;
    provider.bestProducts = products;
}

std::vector<int> nonConflictingTail(
    const std::map<int, std::vector<int>> &forward,
    const std::vector<int> &available,
    std::size_t position,
    int selectedRank)
{
    const auto found = forward.find(selectedRank);
    const std::vector<int> empty;
    const std::vector<int> &neighbors = found == forward.end() ? empty : found->second;
    std::vector<int> result;
    std::size_t neighborIndex = 0;
    for (std::size_t index = position + 1; index < available.size(); ++index) {
        const int candidate = available[index];
        while (neighborIndex < neighbors.size() && neighbors[neighborIndex] < candidate) {
            ++neighborIndex;
        }
        if (neighborIndex < neighbors.size() && neighbors[neighborIndex] == candidate) {
            continue;
        }
        result.push_back(candidate);
    }
    return result;
}

void search(
    AutoProductsProvider &provider,
    const std::vector<int> &available,
    int need,
    long long currentScore,
    long long currentSeedScore,
    std::vector<int> selectedRanks)
{
    if (static_cast<int>(available.size()) < need) return;
    long long upper = currentScore;
    long long seedUpper = currentSeedScore;
    for (int index = 0; index < need; ++index) {
        upper += provider.candidates[static_cast<std::size_t>(available[index])].score;
        seedUpper += provider.candidates[static_cast<std::size_t>(available[index])].seedScore;
    }
    if (!betterThanBest(provider.bestScore, provider.bestSeedScore, upper, seedUpper)) {
        return;
    }
    if (need == 1) {
        if (static_cast<int>(selectedRanks.size()) + 1 != provider.requestedCount) {
            return;
        }
        const AutoProduct &product = provider.candidates[static_cast<std::size_t>(available[0])];
        updateBest(provider, currentScore + product.score, currentSeedScore + product.seedScore, [&]() {
            std::vector<AutoProduct> selected;
            for (int rank : appendRank(selectedRanks, available[0])) {
                selected.push_back(provider.candidates[static_cast<std::size_t>(rank)]);
            }
            return selected;
        }());
        return;
    }
    if (need == 2) {
        for (std::size_t position = 0; position + 1 < available.size(); ++position) {
            const int firstRank = available[position];
            const int secondRank = available[position + 1];
            const AutoProduct &first = provider.candidates[static_cast<std::size_t>(firstRank)];
            const AutoProduct &second = provider.candidates[static_cast<std::size_t>(secondRank)];
            const long long optimistic = currentScore + first.score + second.score;
            const long long seedOptimistic = currentSeedScore + first.seedScore + second.seedScore;
            if (!betterThanBest(provider.bestScore, provider.bestSeedScore, optimistic, seedOptimistic)) {
                break;
            }
            const auto found = provider.forwardConflicts.find(firstRank);
            std::size_t neighborIndex = 0;
            for (std::size_t other = position + 1; other < available.size(); ++other) {
                const int candidate = available[other];
                if (found != provider.forwardConflicts.end()) {
                    const std::vector<int> &neighbors = found->second;
                    while (neighborIndex < neighbors.size() && neighbors[neighborIndex] < candidate) ++neighborIndex;
                    if (neighborIndex < neighbors.size() && neighbors[neighborIndex] == candidate) continue;
                }
                const AutoProduct &secondCandidate = provider.candidates[static_cast<std::size_t>(candidate)];
                std::vector<AutoProduct> products;
                for (int rank : appendRank(appendRank(selectedRanks, firstRank), candidate)) {
                    products.push_back(provider.candidates[static_cast<std::size_t>(rank)]);
                }
                updateBest(
                    provider,
                    currentScore + first.score + secondCandidate.score,
                    currentSeedScore + first.seedScore + secondCandidate.seedScore,
                    products);
                break;
            }
        }
        return;
    }
    const int lastStart = static_cast<int>(available.size()) - need;
    for (int position = 0; position <= lastStart; ++position) {
        const int rank = available[static_cast<std::size_t>(position)];
        long long branchUpper = currentScore + provider.candidates[static_cast<std::size_t>(rank)].score;
        long long branchSeedUpper = currentSeedScore + provider.candidates[static_cast<std::size_t>(rank)].seedScore;
        for (int offset = 1; offset < need; ++offset) {
            branchUpper += provider.candidates[static_cast<std::size_t>(available[static_cast<std::size_t>(position + offset)])].score;
            branchSeedUpper += provider.candidates[static_cast<std::size_t>(available[static_cast<std::size_t>(position + offset)])].seedScore;
        }
        if (!betterThanBest(provider.bestScore, provider.bestSeedScore, branchUpper, branchSeedUpper)) {
            break;
        }
        const std::vector<int> next = nonConflictingTail(
            provider.forwardConflicts,
            available,
            static_cast<std::size_t>(position),
            rank);
        if (static_cast<int>(next.size()) < need - 1) continue;
        search(
            provider,
            next,
            need - 1,
            currentScore + provider.candidates[static_cast<std::size_t>(rank)].score,
            currentSeedScore + provider.candidates[static_cast<std::size_t>(rank)].seedScore,
            appendRank(selectedRanks, rank));
    }
}

std::vector<AutoProduct> loadProducts(
    AutoProductsProvider &provider,
    const std::string &tablePrefix)
{
    const std::string entityField = productIdentifierField(provider.schemaType);
    const std::string linkField = productLinkField(provider.schemaType);
    const std::string productEntity = tableName(tablePrefix, "catalog_product_entity");
    const std::string productWebsite = tableName(tablePrefix, "catalog_product_website");
    const std::string store = tableName(tablePrefix, "store");
    const std::string link = tableName(tablePrefix, "catalog_product_link");
    const std::string productStatus = tableName(tablePrefix, "catalog_product_entity_int");
    const std::string productVisibility = tableName(tablePrefix, "catalog_product_entity_int");
    const std::string eavAttribute = tableName(tablePrefix, "eav_attribute");
    const std::string eavEntityType = tableName(tablePrefix, "eav_entity_type");
    const std::string review = tableName(tablePrefix, "review");
    const std::string reviewEntity = tableName(tablePrefix, "review_entity");
    const std::string ratingVote = tableName(tablePrefix, "rating_option_vote");

    const std::vector<long long> excludeIds = normalizeIds(provider.request.excludeProductIds);
    const std::vector<long long> excludeLinkIds = normalizeIds(provider.request.excludeLinkProductIds);
    const std::vector<long long> visibility = {VisibilityCatalog, VisibilitySearch, VisibilityBoth};

    const std::string approvedReviewSQL =
        "SELECT review.entity_pk_value AS product_id, COUNT(*) AS approved_review_count "
        "FROM " + review + " AS review "
        "INNER JOIN " + reviewEntity + " AS review_entity "
        "ON review_entity.entity_id = review.entity_id AND review_entity.entity_code = 'product' "
        "WHERE review.status_id = " + intString(ReviewApproved) + " "
        "GROUP BY review.entity_pk_value";
    const std::string ratingVoteSQL =
        "SELECT rating_vote.entity_pk_value AS product_id, COUNT(*) AS rating_vote_count "
        "FROM " + ratingVote + " AS rating_vote GROUP BY rating_vote.entity_pk_value";

    std::string excludeCondition;
    if (!excludeIds.empty()) {
        excludeCondition = " AND product_entity." + entityField + " NOT IN (" + placeholders(excludeIds.size()) + ")";
    }
    std::string excludeLinkCondition;
    if (!excludeLinkIds.empty()) {
        excludeLinkCondition = " AND product_link.linked_product_id NOT IN (" + placeholders(excludeLinkIds.size()) + ")";
    }

    const std::string sql =
        "SELECT product_entity." + entityField + " AS id, product_entity.sku, "
        "COALESCE(approved_review_stats.approved_review_count, 0) AS approved_review_count, "
        "COALESCE(rating_vote_stats.rating_vote_count, 0) AS rating_vote_count, "
        "COALESCE(SUM(CASE WHEN product_link.link_type_id = " + intString(LinkTypeRelated) + " THEN 1 ELSE 0 END), 0) AS related_count, "
        "COALESCE(SUM(CASE WHEN product_link.link_type_id = " + intString(LinkTypeUpsell) + " THEN 1 ELSE 0 END), 0) AS upsell_count, "
        "COALESCE(SUM(CASE WHEN product_link.link_type_id = " + intString(LinkTypeCrosssell) + " THEN 1 ELSE 0 END), 0) AS crosssell_count "
        "FROM " + productEntity + " AS product_entity "
        "INNER JOIN " + store + " AS selected_store ON selected_store.store_id = ? "
        "INNER JOIN " + productWebsite + " AS product_website "
        "ON product_website.product_id = product_entity." + entityField
        + " AND product_website.website_id = selected_store.website_id "
        "INNER JOIN " + eavEntityType + " AS product_entity_type "
        "ON product_entity_type.entity_type_code = 'catalog_product' "
        "INNER JOIN " + eavAttribute + " AS status_attribute "
        "ON status_attribute.entity_type_id = product_entity_type.entity_type_id AND status_attribute.attribute_code = 'status' "
        "INNER JOIN " + eavAttribute + " AS visibility_attribute "
        "ON visibility_attribute.entity_type_id = product_entity_type.entity_type_id AND visibility_attribute.attribute_code = 'visibility' "
        "INNER JOIN " + productStatus + " AS product_status_default "
        "ON product_status_default." + linkField + " = product_entity." + linkField
        + " AND product_status_default.attribute_id = status_attribute.attribute_id AND product_status_default.store_id = 0 "
        "LEFT JOIN " + productStatus + " AS product_status_store "
        "ON product_status_store." + linkField + " = product_entity." + linkField
        + " AND product_status_store.attribute_id = status_attribute.attribute_id AND product_status_store.store_id = ? "
        "INNER JOIN " + productVisibility + " AS product_visibility_default "
        "ON product_visibility_default." + linkField + " = product_entity." + linkField
        + " AND product_visibility_default.attribute_id = visibility_attribute.attribute_id AND product_visibility_default.store_id = 0 "
        "LEFT JOIN " + productVisibility + " AS product_visibility_store "
        "ON product_visibility_store." + linkField + " = product_entity." + linkField
        + " AND product_visibility_store.attribute_id = visibility_attribute.attribute_id AND product_visibility_store.store_id = ? "
        "LEFT JOIN " + link + " AS product_link "
        "ON product_link.product_id = product_entity." + entityField
        + " AND product_link.link_type_id IN (" + intString(LinkTypeRelated) + ", " + intString(LinkTypeUpsell) + ", " + intString(LinkTypeCrosssell) + ")"
        + excludeLinkCondition + " "
        "LEFT JOIN (" + approvedReviewSQL + ") AS approved_review_stats ON approved_review_stats.product_id = product_entity." + entityField + " "
        "LEFT JOIN (" + ratingVoteSQL + ") AS rating_vote_stats ON rating_vote_stats.product_id = product_entity." + entityField + " "
        "WHERE product_entity.type_id = ? " + excludeCondition + " "
        "AND COALESCE(product_status_store.value, product_status_default.value) = " + intString(StatusEnabled) + " "
        "AND COALESCE(product_visibility_store.value, product_visibility_default.value) IN (" + placeholders(visibility.size()) + ") "
        "GROUP BY product_entity." + entityField + ", product_entity.sku, approved_review_stats.approved_review_count, rating_vote_stats.rating_vote_count "
        "-- initiator: M2Energetic scheduler";

    std::vector<std::optional<std::string>> bindValues;
    bindValues.push_back(intString(provider.request.storeId));
    bindValues.push_back(intString(provider.request.storeId));
    bindValues.push_back(intString(provider.request.storeId));
    for (long long id : excludeLinkIds) bindValues.push_back(intString(id));
    bindValues.push_back(provider.request.productType);
    for (long long id : excludeIds) bindValues.push_back(intString(id));
    for (long long value : visibility) bindValues.push_back(intString(value));

    const QueryResult queryResult = provider.executor.execute(sql, bindValues);
    std::vector<AutoProduct> products;
    long long maxProductTotal = 0;
    for (const auto &row : queryResult.rows) {
        if (row.size() < 7) continue;
        AutoProduct product;
        product.id = valueAsInt(row[0]);
        product.sku = row[1].value_or("");
        product.approvedReviewCount = valueAsInt(row[2]);
        product.ratingVoteCount = valueAsInt(row[3]);
        product.relatedCount = valueAsInt(row[4]);
        product.upsellCount = valueAsInt(row[5]);
        product.crosssellCount = valueAsInt(row[6]);
        product.reviewPriority = reviewPriority(product.approvedReviewCount, product.ratingVoteCount);
        product.typeCount = typeCount(product.relatedCount, product.upsellCount, product.crosssellCount);
        product.totalLinks = product.relatedCount + product.upsellCount + product.crosssellCount;
        product.seedScore = autoProductSeedScore(provider.request.seed, product.id);
        maxProductTotal = std::max(maxProductTotal, product.totalLinks);
        products.push_back(std::move(product));
    }

    const long long typeWeight = static_cast<long long>(provider.request.limit) * maxProductTotal + 1;
    const long long maxLowerScorePerProduct = 3 * typeWeight + maxProductTotal;
    const long long reviewWeight = static_cast<long long>(provider.request.limit) * maxLowerScorePerProduct + 1;
    for (AutoProduct &product : products) {
        product.score = static_cast<long long>(product.reviewPriority) * reviewWeight
            + static_cast<long long>(product.typeCount) * typeWeight
            + product.totalLinks;
    }
    return products;
}

std::vector<AutoProductConflictPair> loadConflictPairs(
    AutoProductsProvider &provider,
    const std::string &tablePrefix,
    const std::vector<AutoProduct> &products)
{
    if (products.empty()) return {};
    const std::string linkTable = tableName(tablePrefix, "catalog_product_link");
    std::vector<long long> ids;
    ids.reserve(products.size());
    for (const AutoProduct &product : products) ids.push_back(product.id);
    const std::string temporaryTable = tablePrefix + "tmp_rich_product_"
        + sha256Hex(
            std::to_string(::getpid()) + ":" + std::to_string(ids.front()) + ":"
            + std::to_string(ids.size()) + ":" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count())).substr(0, 12);
    const std::string quotedTemporary = "`" + temporaryTable + "`";
    provider.executor.execute(
        "CREATE TEMPORARY TABLE " + quotedTemporary + " (product_id INT UNSIGNED NOT NULL, PRIMARY KEY (product_id)) ENGINE=InnoDB");
    try {
        for (std::size_t startIndex = 0; startIndex < ids.size(); startIndex += AutoProductInsertBatchSize) {
            const std::size_t endIndex = std::min(ids.size(), startIndex + AutoProductInsertBatchSize);
            std::string insertSQL = "INSERT INTO " + quotedTemporary + " (product_id) VALUES ";
            std::vector<std::optional<std::string>> binds;
            for (std::size_t index = startIndex; index < endIndex; ++index) {
                if (index != startIndex) insertSQL += ", ";
                insertSQL += "(?)";
                binds.push_back(intString(ids[index]));
            }
            provider.executor.execute(insertSQL, binds);
        }
        const std::string sql =
            "SELECT DISTINCT LEAST(product_link.product_id, product_link.linked_product_id) AS product_a, "
            "GREATEST(product_link.product_id, product_link.linked_product_id) AS product_b "
            "FROM " + linkTable + " AS product_link "
            "INNER JOIN " + quotedTemporary + " AS candidate_product_one ON candidate_product_one.product_id = product_link.product_id "
            "INNER JOIN " + quotedTemporary + " AS candidate_product_two ON candidate_product_two.product_id = product_link.linked_product_id "
            "WHERE product_link.link_type_id IN (" + intString(LinkTypeRelated) + ", "
            + intString(LinkTypeUpsell) + ", " + intString(LinkTypeCrosssell) + ") "
            "-- initiator: M2Energetic scheduler";
        const QueryResult queryResult = provider.executor.execute(sql);
        std::vector<AutoProductConflictPair> pairs;
        for (const auto &row : queryResult.rows) {
            if (row.size() < 2) continue;
            AutoProductConflictPair pair{valueAsInt(row[0]), valueAsInt(row[1])};
            if (pair.productA != pair.productB) pairs.push_back(pair);
        }
        provider.executor.execute("DROP TEMPORARY TABLE IF EXISTS " + quotedTemporary);
        return pairs;
    } catch (...) {
        try {
            provider.executor.execute("DROP TEMPORARY TABLE IF EXISTS " + quotedTemporary);
        } catch (...) {
        }
        throw;
    }
}

void findInitialFeasibleSolution(
    AutoProductsProvider &provider,
    const std::string &tablePrefix,
    const std::vector<AutoProduct> &products,
    int limit)
{
    std::map<long long, std::map<long long, bool>> conflictCache;
    const int startCount = std::min(AutoProductGreedyStarts, static_cast<int>(products.size()));
    for (int forcedRank = 0; forcedRank < startCount; ++forcedRank) {
        std::vector<AutoProduct> selected;
        std::set<long long> forbidden;
        long long score = 0;
        long long seedScoreValue = 0;
        auto add = [&](const AutoProduct &product) {
            selected.push_back(product);
            score += product.score;
            seedScoreValue += product.seedScore;
            forbidden.insert(product.id);
            auto &cache = conflictCache[product.id];
            if (cache.empty()) {
                const std::string linkTable = tableName(tablePrefix, "catalog_product_link");
                const QueryResult conflicts = provider.executor.execute(
                    "SELECT DISTINCT CASE WHEN product_id = ? THEN linked_product_id ELSE product_id END AS conflict_id "
                    "FROM " + linkTable + " WHERE link_type_id IN (" + intString(LinkTypeRelated) + ", "
                    + intString(LinkTypeUpsell) + ", " + intString(LinkTypeCrosssell) + ") "
                    "AND (product_id = ? OR linked_product_id = ?) -- initiator: M2Energetic scheduler",
                    {intString(product.id), intString(product.id), intString(product.id)});
                for (const auto &row : conflicts.rows) {
                    if (!row.empty()) cache[valueAsInt(row[0])] = true;
                }
            }
            for (const auto &entry : cache) forbidden.insert(entry.first);
        };
        add(products[static_cast<std::size_t>(forcedRank)]);
        for (const AutoProduct &product : products) {
            if (static_cast<int>(selected.size()) == limit) break;
            if (forbidden.find(product.id) != forbidden.end()) continue;
            add(product);
        }
        if (static_cast<int>(selected.size()) == limit) {
            updateBest(provider, score, seedScoreValue, selected);
        }
    }
}

void searchSeeded(
    AutoProductsProvider &provider,
    const std::vector<int> &available,
    int need,
    int currentReviewPriority,
    int currentTypeCount,
    long long currentLinkCount,
    long long currentSeedScore,
    int currentOverlapScore,
    std::vector<int> selectedRanks)
{
    if (need == 0) {
        if (currentReviewPriority == provider.targetReviewPriority
            && currentTypeCount == provider.targetTypeCount
            && currentLinkCount >= provider.minimumLinkCount) {
            const bool worse = provider.bestOverlapScore.has_value()
                && (currentOverlapScore > *provider.bestOverlapScore
                    || (currentOverlapScore == *provider.bestOverlapScore
                        && (currentSeedScore < provider.bestSeedScore.value_or(0)
                            || (currentSeedScore == provider.bestSeedScore.value_or(0)
                                && currentLinkCount <= provider.bestLinkScore.value_or(0)))));
            if (!worse) {
                provider.bestOverlapScore = currentOverlapScore;
                provider.bestSeedScore = currentSeedScore;
                provider.bestLinkScore = currentLinkCount;
                provider.bestProducts.clear();
                for (int rank : selectedRanks) {
                    provider.bestProducts.push_back(provider.candidates[static_cast<std::size_t>(rank)]);
                }
            }
        }
        return;
    }
    if (static_cast<int>(available.size()) < need) return;
    const AutoProductBounds reviewBounds = metricBounds(provider.candidates, available, need, 0);
    const AutoProductBounds typeBounds = metricBounds(provider.candidates, available, need, 1);
    const AutoProductBounds linkBounds = metricBounds(provider.candidates, available, need, 2);
    if (currentReviewPriority + reviewBounds.minimumInt > provider.targetReviewPriority
        || currentReviewPriority + reviewBounds.maximumInt < provider.targetReviewPriority
        || currentTypeCount + typeBounds.minimumInt > provider.targetTypeCount
        || currentTypeCount + typeBounds.maximumInt < provider.targetTypeCount
        || currentLinkCount + linkBounds.maximumInt64 < provider.minimumLinkCount) {
        return;
    }
    if (provider.bestOverlapScore.has_value()) {
        const AutoProductBounds overlapBounds = metricBounds(provider.candidates, available, need, 3);
        const int overlapLower = currentOverlapScore + overlapBounds.minimumInt;
        if (overlapLower != *provider.bestOverlapScore) {
            if (overlapLower > *provider.bestOverlapScore) return;
        } else {
            long long seedUpper = currentSeedScore;
            for (int index = 0; index < need; ++index) {
                seedUpper += provider.candidates[static_cast<std::size_t>(available[static_cast<std::size_t>(index)])].seedScore;
            }
            if (seedUpper != provider.bestSeedScore.value_or(0)) {
                if (seedUpper < provider.bestSeedScore.value_or(0)) return;
            } else if (currentLinkCount + linkBounds.maximumInt64 <= provider.bestLinkScore.value_or(0)) {
                return;
            }
        }
    }
    const int lastStart = static_cast<int>(available.size()) - need;
    for (int position = 0; position <= lastStart; ++position) {
        const int rank = available[static_cast<std::size_t>(position)];
        const AutoProduct &product = provider.candidates[static_cast<std::size_t>(rank)];
        const int nextReview = currentReviewPriority + product.reviewPriority;
        const int nextType = currentTypeCount + product.typeCount;
        if (nextReview > provider.targetReviewPriority || nextType > provider.targetTypeCount) continue;
        searchSeeded(
            provider,
            nonConflictingTail(provider.forwardConflicts, available, static_cast<std::size_t>(position), rank),
            need - 1,
            nextReview,
            nextType,
            currentLinkCount + product.totalLinks,
            currentSeedScore + product.seedScore,
            currentOverlapScore + product.overlapScore,
            appendRank(selectedRanks, rank));
    }
}

void runSeededSearch(
    AutoProductsProvider &provider,
    std::vector<AutoProduct> products,
    int limit,
    long long seed,
    const std::vector<long long> &referenceProductIds,
    const std::vector<AutoProductConflictPair> &conflictPairs)
{
    std::set<long long> reference(referenceProductIds.begin(), referenceProductIds.end());
    for (AutoProduct &product : products) {
        product.seedScore = autoProductSeedScore(seed, product.id);
        product.overlapScore = reference.find(product.id) != reference.end() ? 1 : 0;
    }
    sortBySeededObjective(products);
    provider.candidates = products;
    if (conflictPairs.empty() && static_cast<int>(products.size()) >= limit) {
        const std::vector<AutoProduct> prefix(products.begin(), products.begin() + limit);
        const AutoProductTotals prefixTotals = totals(prefix);
        if (prefixTotals.reviewPriority == provider.targetReviewPriority
            && prefixTotals.typeCount == provider.targetTypeCount
            && prefixTotals.links >= provider.minimumLinkCount) {
            int overlap = 0;
            long long score = 0;
            for (const AutoProduct &product : prefix) {
                overlap += product.overlapScore;
                score += product.seedScore;
            }
            provider.bestOverlapScore = overlap;
            provider.bestSeedScore = score;
            provider.bestLinkScore = prefixTotals.links;
            provider.bestProducts = prefix;
            return;
        }
    }
    provider.forwardConflicts = forwardConflictLists(provider.candidates, conflictPairs);
    provider.bestOverlapScore.reset();
    provider.bestSeedScore.reset();
    provider.bestLinkScore.reset();
    searchSeeded(provider, allRanks(static_cast<int>(provider.candidates.size())), limit, 0, 0, 0, 0, 0, {});
}

long long singleProductSeedMinimumLinkCount(
    const std::vector<AutoProduct> &products,
    const AutoProductTotals &strictTotals)
{
    std::vector<long long> eligible;
    for (const AutoProduct &product : products) {
        if (product.reviewPriority != strictTotals.reviewPriority || product.typeCount != strictTotals.typeCount) continue;
        eligible.push_back(product.totalLinks);
    }
    if (eligible.empty()) return strictTotals.links;
    std::sort(eligible.begin(), eligible.end(), std::greater<long long>());
    const std::size_t index = static_cast<std::size_t>(
        std::min(MinSingleProductSeedCandidates, static_cast<int>(eligible.size())) - 1);
    return eligible[index];
}

} // namespace


AutoProductsRequest parseAutoProductsRequest(const YamlNode &values)
{
    if (values.type != YamlNode::Type::Mapping) {
        throw std::runtime_error("auto_products_provider payload must be an object");
    }
    AutoProductsRequest result;
    result.mysqlConnection = requiredString(&values, "mysql_connection");
    MysqlExecutor::parseConnectionString(result.mysqlConnection);
    result.tablePrefix = optionalString(&values, "table_prefix").value_or("");
    const YamlNode *storeId = yamlField(&values, "store_id");
    if (storeId == nullptr) {
        throw std::runtime_error("store_id required");
    }
    result.storeId = integerValue(storeId, "store_id");
    if (result.storeId <= 0) {
        throw std::runtime_error("store_id must be greater than 0");
    }
    result.productType = trim(requiredString(&values, "product_type"));
    if (result.productType.empty()) {
        throw std::runtime_error("product_type must not be empty");
    }
    if (const YamlNode *limit = yamlField(&values, "limit")) {
        const long long parsed = integerValue(limit, "limit");
        if (parsed < 1) {
            throw std::runtime_error("limit must be greater than 0");
        }
        if (parsed > MaxAutoProductsLimit) {
            throw std::runtime_error(
                "limit must be between 1 and " + std::to_string(MaxAutoProductsLimit));
        }
        result.limit = static_cast<int>(parsed);
    }
    if (const YamlNode *seed = yamlField(&values, "seed"); seed != nullptr && seed->type != YamlNode::Type::Null) {
        result.seed = integerValue(seed, "seed");
    }
    if (const YamlNode *maxLinkLoss = yamlField(&values, "max_link_loss")) {
        const long long parsed = integerValue(maxLinkLoss, "max_link_loss");
        if (parsed < 0) {
            throw std::runtime_error("max_link_loss cannot be negative");
        }
        result.maxLinkLoss = static_cast<int>(parsed);
    }
    if (const YamlNode *excluded = yamlField(&values, "exclude_product_ids")) {
        result.excludeProductIds = positiveIntList(excluded, "exclude_product_ids");
    }
    if (const YamlNode *excluded = yamlField(&values, "exclude_link_product_ids")) {
        result.excludeLinkProductIds = positiveIntList(excluded, "exclude_link_product_ids");
    }
    return result;
}

std::string resolveSchemaType(const std::string &tablePrefix, MysqlExecutor &executor)
{
    return resolveSchemaTypeForRoot("", tablePrefix, executor);
}

std::vector<long long> provideAutoProducts(
    const AutoProductsRequest &request,
    const std::string &schemaType,
    MysqlExecutor &executor)
{
    if (request.storeId <= 0) {
        throw std::runtime_error("store_id must be greater than 0");
    }
    if (request.limit < 1 || request.limit > MaxAutoProductsLimit) {
        throw std::runtime_error(
            "limit must be between 1 and " + std::to_string(MaxAutoProductsLimit));
    }
    const int maxLinkLoss = request.maxLinkLoss.value_or(DefaultAutoProductsMaxLinkLoss);
    const std::string tablePrefix = trim(request.tablePrefix);
    for (unsigned char character : tablePrefix) {
        const bool valid = (character >= 'a' && character <= 'z')
            || (character >= 'A' && character <= 'Z')
            || (character >= '0' && character <= '9')
            || character == '_';
        if (!valid) {
            throw std::runtime_error("invalid magento table prefix");
        }
    }
    AutoProductsProvider provider(request, executor, schemaType);
    provider.candidates = loadProducts(provider, tablePrefix);
    const std::vector<AutoProduct> allProducts = provider.candidates;
    for (AutoProduct &product : provider.candidates) product.seedScore = 0;
    int limit = request.limit;
    if (static_cast<int>(provider.candidates.size()) < limit) {
        limit = static_cast<int>(provider.candidates.size());
        provider.requestedCount = limit;
    }
    if (limit == 0) return {};

    sortByScore(provider.candidates);
    findInitialFeasibleSolution(provider, tablePrefix, provider.candidates, limit);
    provider.candidates = removeUnableToBeatBest(provider.candidates, limit, provider.bestScore, provider.bestSeedScore);
    if (static_cast<int>(provider.candidates.size()) >= limit) {
        const std::vector<AutoProductConflictPair> pairs = loadConflictPairs(provider, tablePrefix, provider.candidates);
        provider.forwardConflicts = forwardConflictLists(provider.candidates, pairs);
        search(provider, allRanks(static_cast<int>(provider.candidates.size())), limit, 0, 0, {});
    }
    if (!provider.bestScore.has_value() || static_cast<int>(provider.bestProducts.size()) != limit) {
        throw std::runtime_error(
            "no set of " + std::to_string(limit) + " mutually unlinked products exists");
    }
    if (request.seed.has_value()) {
        const AutoProductTotals strictTotals = totals(provider.bestProducts);
        long long minimumLinkCount = std::max(0LL, strictTotals.links - static_cast<long long>(maxLinkLoss));
        if (maxLinkLoss > 0) {
            minimumLinkCount = std::min(
                minimumLinkCount,
                static_cast<long long>(std::ceil(
                    static_cast<double>(strictTotals.links * MinSeededLinkPercent) / 100.0)));
        }
        if (limit == 1 && maxLinkLoss > 0) {
            minimumLinkCount = std::min(
                minimumLinkCount,
                singleProductSeedMinimumLinkCount(allProducts, strictTotals));
        }
        std::vector<AutoProduct> seededProducts = filterForSeededSearch(
            allProducts, limit, strictTotals.reviewPriority, strictTotals.typeCount, minimumLinkCount);
        if (static_cast<int>(seededProducts.size()) >= limit) {
            provider.targetReviewPriority = strictTotals.reviewPriority;
            provider.targetTypeCount = strictTotals.typeCount;
            provider.minimumLinkCount = minimumLinkCount;
            std::vector<AutoProductConflictPair> conflictPairs;
            if (canConflict(seededProducts)) {
                conflictPairs = loadConflictPairs(provider, tablePrefix, seededProducts);
            }
            std::vector<long long> reference;
            if (*request.seed % 2 == 0) {
                runSeededSearch(provider, seededProducts, limit, *request.seed - 1, reference, conflictPairs);
                for (const AutoProduct &product : provider.bestProducts) reference.push_back(product.id);
            }
            runSeededSearch(provider, seededProducts, limit, *request.seed, reference, conflictPairs);
        }
    }
    std::vector<long long> ids;
    for (const AutoProduct &product : provider.bestProducts) ids.push_back(product.id);
    return ids;
}

AutoProductsResponse handleAutoProductsRequest(
    const YamlNode &values,
    const std::string &magentoRoot,
    std::chrono::seconds timeout,
    const std::string &remoteAddress)
{
    AutoProductsResponse response;
    try {
        AutoProductsRequest request = parseAutoProductsRequest(values);
        MysqlExecutor executor(request.mysqlConnection, timeout);
        const std::string schemaType = resolveSchemaTypeForRoot(
            magentoRoot,
            request.tablePrefix,
            executor);
        response.productIds = provideAutoProducts(request, schemaType, executor);
        logLine(
            "auto products provider selected " + std::to_string(response.productIds.size())
            + " " + request.productType + " product(s) for " + remoteAddress);
    } catch (const std::exception &exception) {
        response.error = exception.what();
        logLine("auto products provider error for " + remoteAddress + ": " + exception.what());
    }
    return response;
}

std::string encodeAutoProductsResponse(const AutoProductsResponse &response)
{
    YamlNode root;
    root.type = YamlNode::Type::Mapping;
    YamlNode messageType;
    messageType.type = YamlNode::Type::Scalar;
    messageType.scalarKind = YamlNode::ScalarKind::String;
    messageType.value = response.messageType;
    root.mapping.emplace_back("message_type", std::move(messageType));
    YamlNode ids;
    ids.type = YamlNode::Type::Sequence;
    for (long long id : response.productIds) {
        YamlNode value;
        value.type = YamlNode::Type::Scalar;
        value.scalarKind = YamlNode::ScalarKind::Integer;
        value.value = std::to_string(id);
        ids.sequence.push_back(std::move(value));
    }
    root.mapping.emplace_back("product_ids", std::move(ids));
    if (!response.error.empty()) {
        YamlNode error;
        error.type = YamlNode::Type::Scalar;
        error.scalarKind = YamlNode::ScalarKind::String;
        error.value = response.error;
        root.mapping.emplace_back("error", std::move(error));
    }
    return encodeJson(root);
}

} // namespace detail
} // namespace m2energetic
