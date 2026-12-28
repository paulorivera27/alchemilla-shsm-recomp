// SPDX-License-Identifier: GPL-3.0-or-later
/** @file Unit tests for what the menu in the game asks of the launcher. */
#include "request.hpp"

#include "scratch.hpp"
#include "test_util.h"

#include <fstream>
#include <unistd.h>

using namespace launcher;

namespace {

/** Returns the request read from a file with this text. */
Request read(const std::filesystem::path& file, const char* text) {
    std::ofstream(file) << text;
    return take_request(file);
}

} // namespace

int main() {
    const Scratch scratch;
    const std::filesystem::path file = scratch / "state/request";
    std::string reason;
    check(take_request(file).kind == RequestKind::None, "no file is no request");
    check(write_request(file, {RequestKind::Restart, {}}, reason), "a request is written, its folder made");
    check(take_request(file).kind == RequestKind::Restart, "a restart is read back");
    check(take_request(file).kind == RequestKind::None, "a request counts once");
    check(write_request(file, {RequestKind::Restore, "a copy"}, reason), "a restore is written");
    const Request restore = take_request(file);
    check(restore.kind == RequestKind::Restore && restore.copy == "a copy", "a restore keeps the name of its copy");
    for (const char* text : {"", "\n", "restore", "restore ", "restarted", "Restart", "quit"})
        check(read(file, text).kind == RequestKind::None, "any other text is no request");
    check(!std::filesystem::exists(file), "nor does it stay");
    check(write_request(file, {RequestKind::Restart, {}}, reason), "written again");
    std::filesystem::permissions(file.parent_path(),
                                 std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
    check(geteuid() == 0 || take_request(file).kind == RequestKind::None, "a request that would stay does not count");
    std::filesystem::permissions(file.parent_path(), std::filesystem::perms::owner_all);
    std::ofstream(scratch / "plain") << "";
    check(!write_request(scratch / "plain/request", {RequestKind::Restart, {}}, reason) && !reason.empty(),
          "a request that cannot be written has a reason");
    return test_finish("launcher requests: ok");
}
