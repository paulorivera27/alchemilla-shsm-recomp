// SPDX-License-Identifier: GPL-3.0-or-later
#include "disc_import.hpp"
#include "scratch.hpp"
#include "test_util.h"

#include <chrono>
#include <thread>

using namespace launcher;
namespace fs = std::filesystem;

namespace {

/** One entry of a synthetic disc file table. */
std::string entry(bool folder, unsigned value, unsigned size) {
    std::string bytes(12, '\0');
    bytes[0] = folder ? 1 : 0;
    for (int i = 0; i < 4; i++) {
        bytes[static_cast<std::size_t>(4 + i)] = static_cast<char>(value >> (24 - 8 * i));
        bytes[static_cast<std::size_t>(8 + i)] = static_cast<char>(size >> (24 - 8 * i));
    }
    return bytes;
}

/** Only files count, and a table that ends early counts as unreadable. */
void test_table(const Scratch& scratch) {
    const std::string table = entry(true, 0, 4) + entry(false, 8, 70000) + entry(true, 0, 4) + entry(false, 9, 5);
    put(scratch / "fst", table + "names");
    check(listed_bytes(scratch / "fst") == 70005, "the bytes of two files");
    put(scratch / "short", table.substr(0, 30));
    check(listed_bytes(scratch / "short") == 0 && listed_bytes(scratch / "none") == 0, "no table");
}

/** The disc must be one this computer is set up for, when it is set up for any. */
void test_problem() {
    check(disc_problem("AB1E23", {}).empty() && disc_problem("AB1E23", {"AB1E23"}).empty(), "the right disc");
    check(disc_problem("AB1P23", {"AB1E23"}).find("another region (AB1P23, European)") != std::string::npos, "region");
    check(disc_problem("ZZ1E23", {"AB1E23"}).find("a different game") != std::string::npos, "another game");
    check(disc_problem("AB1E99", {"AB1E23"}).find("different edition") != std::string::npos, "another edition");
    check(disc_problem("", {}).find("not a readable disc image") != std::string::npos, "no disc ID");
    check(disc_problem("AB1E", {}).find("a different game (AB1E)") != std::string::npos, "a short disc ID");
}

/** Images are found by their ending, in the order of the kinds. */
void test_find(const Scratch& scratch) {
    const GamePaths paths{scratch / "images", {}, {}};
    check(find_image(paths).empty(), "no folder");
    put(paths.source / "private/notes.txt", "x");
    check(find_image(paths).empty(), "no image");
    put(paths.source / "private/a.iso", "x");
    put(paths.source / "private/b.rvz", "x");
    check(find_image(paths).filename() == "b.rvz", "the first kind");
}

/** A source tree with the real script and a stand-in for nodtool that knows the images good, bad, slow and far. */
GamePaths tree(const Scratch& scratch) {
    const GamePaths paths{scratch / "tree", scratch / "tree/build", {}};
    fs::create_directories(paths.source / "scripts");
    fs::copy_file(ALCHEMILLA_SOURCE_DIR "/scripts/extract-disc.sh", paths.source / "scripts/extract-disc.sh");
    put(paths.source / "private/maps/AB1E23.map", "x");
    for (const char* name : {"good.iso", "bad.iso", "slow.iso", "far.iso", "text.iso"})
        put(scratch / "in put" / name, "x");
    put(scratch / "nodtool", "#!/bin/sh\n"
                             "shift\n"
                             "case \"$1 $*\" in\n"
                             "info*text*) exit 1 ;;\n"
                             "info*far*) echo 'Game ID: AB1P23' ;;\n"
                             "info*) echo 'Game ID: AB1E23' ;;\n"
                             "extract*bad*) mkdir -p \"$4/files\"; echo 'error: broken block' >&2; exit 1 ;;\n"
                             "extract*) mkdir -p \"$4/sys\" \"$4/files\"; cp \"$TABLE\" \"$4/sys/fst.bin\"\n"
                             "  echo hello >\"$4/files/one\"\n"
                             "  case \"$3\" in *slow*) sleep 30 ;; *) sleep 1 ;; esac\n"
                             "  echo x >\"$4/sys/main.dol\" ;;\n"
                             "esac\n");
    fs::permissions(scratch / "nodtool", fs::perms::owner_all);
    put(scratch / "table", entry(true, 0, 2) + entry(false, 0, 10));
    setenv("NODTOOL", (scratch / "nodtool").c_str(), 1);
    setenv("TABLE", (scratch / "table").c_str(), 1);
    return paths;
}

/** Waits until test holds for the import's state; false after ten seconds. */
bool wait_for(const DiscImport& import, const std::function<bool(const ImportState&)>& test) {
    for (int i = 0; i < 1000; i++) {
        if (test(import.state()))
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

bool ended(const ImportState& state) {
    return !state.running();
}

/** True when only the game itself is left in the folder of the extracted games. */
bool only(const fs::path& game) {
    std::size_t count = 0;
    for (const fs::directory_entry& entry : fs::directory_iterator(game.parent_path()))
        count += entry.path().filename().string().find(".AB1E23.") == 0 ? 1 : 0;
    return count == 0;
}

/** Good, wrong, broken and cancelled imports, and what each leaves on the disk. */
void test_import(const Scratch& scratch) {
    const GamePaths paths = tree(scratch);
    const fs::path game = paths.source / "private/extracted/AB1E23";
    std::atomic<int> changes{0};
    DiscImport import(paths, scratch / "state/disc.log", [&] { changes++; });
    const auto run = [&](const char* image) {
        import.start(scratch / "in put" / image);
        return wait_for(import, ended);
    };
    check(run("text.iso") && import.state().step == ImportStep::Failed, "not an image");
    check(!import.state().log_lines.empty(), "with the script's reason");
    check(run("far.iso") && import.state().message.find("another region") != std::string::npos, "another region");
    check(!fs::exists(paths.source / "private/extracted"), "nothing is written for a wrong disc");
    check(run("bad.iso") && import.state().step == ImportStep::Failed, "a broken image");
    check(import.state().log_lines == std::vector<std::string>{"error: broken block"}, "the error line");
    check(only(game) && !fs::exists(game), "a failed copy is removed");

    import.start(scratch / "in put/slow.iso");
    check(wait_for(import, [](const ImportState& state) { return state.copied == 6 && state.total == 10; }),
          "progress");
    import.cancel();
    check(wait_for(import, ended) && import.state().step == ImportStep::Cancelled, "cancelled");
    check(only(game) && !fs::exists(game), "a cancelled copy is removed");

    put(game / "sys/main.dol", "old");
    put(game / "old", "x");
    check(run("bad.iso") && get(game / "sys/main.dol") == "old", "a failure keeps the files that were there");
    check(run("good.iso") && import.state().step == ImportStep::Done, "a good image");
    check(get(game / "files/one") == "hello\n" && !fs::exists(game / "old") && only(game), "the new files");

    const std::string dead = "999999999";
    fs::rename(game, game.parent_path() / (".AB1E23.old." + dead));
    put(game.parent_path() / (".AB1E23.stage." + dead) / "sys/main.dol", "half");
    check(run("bad.iso") && only(game) && get(game / "files/one") == "hello\n", "a killed swap is taken back");

    put(game / "old", "x");
    put(scratch / "slow/mv", "#!/bin/sh\nsleep 1\nexec /bin/mv \"$@\"\n");
    fs::permissions(scratch / "slow/mv", fs::perms::owner_all);
    const std::string path = std::getenv("PATH");
    setenv("PATH", ((scratch / "slow").string() + ":" + path).c_str(), 1);
    import.start(scratch / "in put/good.iso");
    check(wait_for(import, [&](const ImportState&) { return import.state().running() && !fs::exists(game); }),
          "the swap");
    import.cancel();
    check(wait_for(import, ended) && import.state().step == ImportStep::Done, "a swap is not cancelled");
    check(get(game / "files/one") == "hello\n" && !fs::exists(game / "old") && only(game), "nor cut short");
    setenv("PATH", path.c_str(), 1);

    setenv("NODTOOL", (scratch / "no tool").c_str(), 1);
    check(run("good.iso") && import.state().message == "The tool that reads disc images is not available.", "no tool");
    check(changes > 8, "each step is reported");
}

} // namespace

int main() {
    const Scratch scratch;
    test_table(scratch);
    test_problem();
    test_find(scratch);
    test_import(scratch);
    return test_finish("launcher disc import: ok");
}
