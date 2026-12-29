#pragma once

#include <string>

namespace m2energetic {
namespace detail {

// Runs the standalone scheduler daemon until a terminating signal arrives.
// Returns a process exit code. Configuration errors are logged before returning.
int runSchedulerDaemon(int argc, char **argv);

} // namespace detail
} // namespace m2energetic
