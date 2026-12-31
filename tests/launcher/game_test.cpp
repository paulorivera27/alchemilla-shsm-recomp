// SPDX-License-Identifier: GPL-3.0-or-later
#include "game.hpp"
#include "scratch.hpp"
#include "test_util.h"

#include <cstdlib>
#include <unistd.h>

using namespace launcher;
namespace fs = std::filesystem;

namespace {

/** Writes a shell script that can be started. */
fs::path script(const fs::path& path, const std::string& body) {
    put(path, "#!/bin/sh\n" + body);
    fs::permissions(path, fs::perms::owner_all);
    return path;
}

/** Each missing thing is named, and nothing is missing once all are there. */
void test_files(const Scratch& scratch) {
    const GamePaths paths{
        scratch / "source", scratch / "source/private", scratch / "build", scratch / "build/runner", {}};
    check(find_game(paths).missing.size() == 4, "neither runner nor game, nor module, nor maps");
    script(paths.runner, "exit 0\n");
    const fs::path game = paths.source / "private/extracted/AB1C23";
    put(game / "sys/main.dol", "x");
    check(find_game(paths).missing.size() == 3 && find_game(paths).needs_disc, "a game without its header");
    put(game / "sys/boot.bin", "AB1C23 made up");
    fs::create_directories(game / "files");
    check(find_game(paths).disc_id == "AB1C23" && find_game(paths).missing.size() == 2, "no module and no maps");
    check(!find_game(paths).needs_disc && known_discs(paths).empty(), "the disc is not needed");
    put(paths.build / "modules-o3/AB1C23/active-module.txt", "build/module\n");
    check(find_game(paths).missing.size() == 2, "a module that is recorded but gone");
    put(paths.source / "build/module", "x");
    for (const char* kind : {"map", "verified.map", "ax-layout", "gx-layout", "kpad-layout"})
        put(paths.source / "maps" / (std::string("AB1C23.") + kind), "x");
    check(find_game(paths).missing.empty(), "everything is there");
    fs::rename(game, scratch / "aside");
    check(find_game(paths).missing.size() == 1 && find_game(paths).needs_disc, "only the game's files");
    fs::remove(paths.source / "maps/AB1C23.map");
    check(find_game(paths).missing.back().how.find("AB1C23.map.") != std::string::npos, "the one map that is gone");
    put(paths.source / "maps/AB1C23.map", "x");
    fs::rename(scratch / "aside", game);
    put(paths.source / "private/extracted/two/sys/main.dol", "x");
    check(find_game(paths).missing.size() == 1, "two games");
    fs::rename(paths.source / "private/extracted/two", paths.source / "private/extracted/.AB1C23.stage.1");
    check(find_game(paths).missing.empty(), "an unfinished copy is no game");
    put(paths.source / "maps/README.md", "x");
    check(known_discs(paths) == std::vector<std::string>{"AB1C23"}, "only maps count");
    put(paths.source / "maps/ZZ1C23.map", "x");
    fs::rename(game, paths.source / "private/extracted/other");
    fs::remove_all(paths.source / "private/extracted/other/files");
    check(!find_game(paths).needs_disc && find_game(paths).missing.size() == 1, "a folder with another name");
    fs::remove_all(paths.source / "private/extracted/other");
    check(find_game(paths).missing.size() == 1, "one of two known games is complete");
    fs::remove(paths.source / "build/module");
    check(find_game(paths).missing.size() == 3, "none of two known games is complete");
    check(save_folder("/nand", "AB1C23") == "/nand/title/00010000/41423143/data", "the save folder");
}

/** Runs a script as the game and returns how it ended. */
SessionEnd run(const Scratch& scratch, const std::string& body, const Environment& variables = {}) {
    Session session(scratch / "state/game.log");
    std::string message;
    if (!session.start(script(scratch / "runner", body), variables, message))
        return {message, {}, {}};
    return session.wait();
}

/** The game gets the variables; its end is told apart; the log is kept once more. */
void test_session(const Scratch& scratch) {
    setenv("ALCHEMILLA_GX", "shadow", 1);
    setenv("ALCHEMILLA_RES_OTHER", "kept", 1);
    const SessionEnd good = run(scratch,
                                "echo \"$ALCHEMILLA_GX $ALCHEMILLA_RES $ALCHEMILLA_RES_OTHER\"\n"
                                "echo 'window size at the end: 800x600'\nexit 0\n",
                                {{"ALCHEMILLA_RES", "720p"}});
    check(good.message.empty() && good.window_size == "800x600", "a normal end");
    check(get(scratch / "state/game.log").starts_with("aurora 720p kept\n"), "the variables arrive");

    const SessionEnd bad = run(scratch, "echo start\necho 'error: no map' >&2\necho after\nexit 2\n");
    check(!bad.message.empty() && bad.log_lines == std::vector<std::string>{"error: no map"}, "the error line");
    check(get(scratch / "state/game.log.previous").starts_with("aurora 720p"), "the log before is kept");

    const SessionEnd plain = run(scratch, "for i in 1 2 3 4 5 6 7 8; do echo line $i; done\necho '[hb] x'\n"
                                          "echo '[aurora] aurora::gfx: packet peak: 1' >&2\nexit 1\n");
    check(plain.log_lines.size() == 6 && plain.log_lines.back() == "line 8", "else the last lines");

    const SessionEnd crash = run(scratch, "echo last words\nkill -SEGV $$\n");
    check(crash.message.find("crashed") != std::string::npos && crash.log_lines.size() == 1, "a crash");

    Session session(scratch / "state/game.log");
    std::string message;
    check(!session.start(scratch / "nothing", {}, message) && !message.empty(), "a runner that does not exist");
}

/** A program is running when a process has it as its executable. */
void test_running(const Scratch& scratch) {
    check(is_running("/proc/self/exe"), "this program runs");
    put(scratch / "idle", "x");
    check(!is_running(scratch / "idle"), "a file nobody runs");
    check(!is_in_use(scratch / "idle") && !is_in_use(""), "a file nobody has open");
    const std::ifstream open_file(scratch / "idle");
    check(is_in_use(scratch / "idle") && is_in_use((scratch / "idle").parent_path()), "a file that is open");
}

} // namespace

int main() {
    const Scratch scratch;
    test_files(scratch);
    test_session(scratch);
    test_running(scratch);
    return test_finish("launcher game: ok");
}
