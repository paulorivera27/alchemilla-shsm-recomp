// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <ctime>
#include <string>

namespace launcher {

/** Writes moment as YYYY-MM-DD HH:MM:SS in local time; empty when it cannot be written. */
std::string local_time(std::time_t moment);

} // namespace launcher
