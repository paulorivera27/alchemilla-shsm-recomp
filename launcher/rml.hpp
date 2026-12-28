// SPDX-License-Identifier: GPL-3.0-or-later
/** @file The pieces the pages are built from. */
#pragma once

#include <string>

namespace launcher {

/** Text made safe for a document. */
std::string safe(const std::string& text);

/** A button of the page: action names what a press does. */
std::string button(const std::string& action, const std::string& label, const std::string& style = "",
                   const std::string& argument = "");

/** The row of a value that can be stepped through, with a bar for a number; the value is filled in later. */
std::string row(const std::string& key, const std::string& label, bool has_bar);

} // namespace launcher
