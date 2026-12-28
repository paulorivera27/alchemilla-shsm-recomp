// SPDX-License-Identifier: GPL-3.0-or-later
#include "clock.hpp"

namespace launcher {

std::string local_time(std::time_t moment) {
    std::tm local{};
    char text[32];
    if (!localtime_r(&moment, &local) || std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &local) == 0)
        return {};
    return text;
}

} // namespace launcher
