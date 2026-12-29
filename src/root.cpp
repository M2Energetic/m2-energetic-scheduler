#include "root.hpp"

#include <cstdlib>
#include <filesystem>
#include <stdexcept>

namespace fs = std::filesystem;

namespace m2energetic {
namespace detail {

std::string discoverMagentoRoot()
{
    const char *configuredRoot = std::getenv("M2ENERGETIC_MAGENTO_ROOT");
    if (configuredRoot != nullptr && *configuredRoot != '\0') {
        std::error_code configuredError;
        const fs::path configured = fs::weakly_canonical(configuredRoot, configuredError);
        if (!configuredError && fs::is_directory(configured, configuredError)) {
            return configured.string();
        }
    }

    std::error_code error;
    fs::path candidate = fs::current_path(error);
    if (error || candidate.empty()) {
        throw std::runtime_error("failed to determine Magento root path from current working directory");
    }

    while (!candidate.empty()) {
        const fs::path schedulePath = candidate / "var" / "energetic" / "schedules";
        const fs::path resourceConnectionPath = candidate / "vendor" / "magento" / "framework" / "App" / "ResourceConnection.php";
        const fs::path mageOSResourceConnectionPath = candidate / "vendor" / "mage-os" / "framework" / "App" / "ResourceConnection.php";
        error.clear();
        if (fs::is_directory(schedulePath, error)
            || fs::exists(resourceConnectionPath, error)
            || fs::exists(mageOSResourceConnectionPath, error)) {
            const fs::path canonical = fs::weakly_canonical(candidate, error);
            if (!error && !canonical.empty()) {
                return canonical.string();
            }
        }
        const fs::path parent = candidate.parent_path();
        if (parent == candidate) {
            break;
        }
        candidate = parent;
    }

    throw std::runtime_error("Magento root not found above the current working directory");
}

} // namespace detail
} // namespace m2energetic
