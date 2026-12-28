// SPDX-License-Identifier: GPL-3.0-or-later
#include "rml.hpp"

#include <RmlUi/Core/StringUtilities.h>

namespace launcher {

std::string safe(const std::string& text) {
    return Rml::StringUtilities::EncodeRml(text);
}

std::string button(const std::string& action, const std::string& label, const std::string& style,
                   const std::string& argument) {
    return "<div class=\"item button " + style + "\" action=\"" + action + "\" argument=\"" + safe(argument) + "\">" +
           safe(label) + "</div>";
}

std::string row(const std::string& key, const std::string& label, bool has_bar) {
    return "<div class=\"item row\" option=\"" + key + "\"><div class=\"name\">" + safe(label) +
           "<div class=\"note\"></div></div>" + (has_bar ? "<div class=\"bar\"><div class=\"fill\"></div></div>" : "") +
           "<div class=\"stepper\"><div class=\"arrow less\">&lt;</div><div class=\"value\"></div>"
           "<div class=\"arrow more\">&gt;</div></div></div>";
}

} // namespace launcher
