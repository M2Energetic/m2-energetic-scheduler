#include "schedule_validation.hpp"

#include <functional>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace m2energetic {
namespace detail {

void validateScheduleGraph(const CompiledSchedule &schedule)
{
    std::unordered_map<long, std::size_t> positions;
    positions.reserve(schedule.queries.size());
    for (std::size_t position = 0; position < schedule.queries.size(); ++position) {
        const long index = schedule.queries[position].index;
        if (!positions.emplace(index, position).second) {
            throw std::runtime_error(schedule.path + ": duplicate query index " + std::to_string(index));
        }
    }

    std::vector<std::vector<std::size_t>> dependencies(schedule.queries.size());
    for (std::size_t position = 0; position < schedule.queries.size(); ++position) {
        const CompiledQuery &query = schedule.queries[position];
        std::set<long> unique;
        std::vector<long> indexes = query.parentIndexes;
        indexes.insert(indexes.end(), query.iteratorContextDriverIndexes.begin(), query.iteratorContextDriverIndexes.end());
        for (long dependency : indexes) {
            if (dependency == query.index) {
                throw std::runtime_error(schedule.path + ": query " + std::to_string(query.index) + " depends on itself");
            }
            const auto found = positions.find(dependency);
            if (found == positions.end()) {
                throw std::runtime_error(schedule.path + ": query " + std::to_string(query.index)
                    + " references missing dependency " + std::to_string(dependency));
            }
            if (unique.insert(dependency).second) {
                dependencies[position].push_back(found->second);
            }
        }
    }

    std::vector<unsigned char> state(schedule.queries.size(), 0);
    std::function<void(std::size_t)> visit = [&](std::size_t position) {
        if (state[position] == 1) {
            throw std::runtime_error(schedule.path + ": query dependency graph contains a cycle");
        }
        if (state[position] == 2) {
            return;
        }
        state[position] = 1;
        for (std::size_t dependency : dependencies[position]) {
            visit(dependency);
        }
        state[position] = 2;
    };
    for (std::size_t position = 0; position < schedule.queries.size(); ++position) {
        visit(position);
    }
}

} // namespace detail
} // namespace m2energetic
