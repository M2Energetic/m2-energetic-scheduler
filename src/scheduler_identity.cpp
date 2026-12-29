#include "scheduler_identity.hpp"

#include "hash.hpp"

#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace m2energetic {
namespace detail {

std::string executablePath()
{
    std::error_code error;
    std::string path = fs::read_symlink("/proc/self/exe", error).string();
    if (error) {
        return {};
    }
    // After the binary is replaced on disk, /proc/self/exe reports the old
    // inode as "<path> (deleted)". Strip the suffix so the autorestart watcher
    // can hash and exec the new file at the same path.
    static const std::string deletedSuffix = " (deleted)";
    if (path.size() > deletedSuffix.size()
        && path.compare(path.size() - deletedSuffix.size(), deletedSuffix.size(), deletedSuffix) == 0) {
        path.erase(path.size() - deletedSuffix.size());
    }
    return path;
}

std::string executableHash()
{
    const fs::path path = executablePath();
    if (path.empty()) {
        return {};
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    const std::string content(
        (std::istreambuf_iterator<char>(input)),
        std::istreambuf_iterator<char>());
    return hashStringHex(content, "md5");
}

} // namespace detail
} // namespace m2energetic
