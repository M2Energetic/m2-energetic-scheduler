#pragma once

#include <string>

namespace m2energetic {
namespace detail {

// Returns the local timestamp used for every scheduler log line.
std::string logTimestamp();

// Writes one timestamped line to the scheduler log stream (stderr, which the
// daemon redirects to var/energetic/scheduler/process.log). Thread-safe.
void logLine(const std::string &message);

} // namespace detail
} // namespace m2energetic
