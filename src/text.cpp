#include "text.hpp"

#include <cctype>
#include <cstring>

namespace m2energetic {
namespace detail {

std::string trim(const std::string &value)
{
    std::size_t first = 0;
    while (first < value.size() && std::isspace(static_cast<unsigned char>(value[first]))) {
        ++first;
    }

    std::size_t last = value.size();
    while (last > first && std::isspace(static_cast<unsigned char>(value[last - 1]))) {
        --last;
    }

    return value.substr(first, last - first);
}

bool startsWith(const std::string &value, std::size_t offset, const char *prefix)
{
    const std::size_t length = std::char_traits<char>::length(prefix);
    return offset + length <= value.size() && value.compare(offset, length, prefix) == 0;
}

} // namespace detail
} // namespace m2energetic
