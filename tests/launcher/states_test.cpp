// SPDX-License-Identifier: GPL-3.0-or-later
#include "scratch.hpp"
#include "states.hpp"
#include "test_util.h"

using namespace launcher;
namespace fs = std::filesystem;

namespace {

/** The states come by slot; files of other games, other slots and folders are left out. */
void test_list(const Scratch& scratch) {
    const fs::path folder = scratch / "states";
    check(States(folder, "ABCD01").list().empty(), "a missing folder holds none");
    for (const char* name : {"ABCD01-3-before.state", "ABCD01-3.state", "ABCD01-1.state", "ABCD01-10.state",
                             "ABCD01-0.state", "WXYZ01-2.state", "ABCD01-4.state.part", "ABCD01-5.state.old"})
        put(folder / name, "12345");
    fs::create_directories(folder / "ABCD01-6.state");
    const std::vector<SavedState> states = States(folder, "ABCD01").list();
    check(states.size() == 3, "three states of this game");
    if (states.size() != 3)
        return;
    check(states[0].slot == 1 && !states[0].previous, "the first slot comes first");
    check(states[1].slot == 3 && !states[1].previous && states[2].slot == 3 && states[2].previous,
          "the state before follows the one of its slot");
    check(states[0].bytes == 5 && states[0].time.size() == 19 && states[0].time[10] == ' ', "size and time");
    check(States(folder, "").list().empty() && States({}, "ABCD01").list().empty(), "no disc or no folder, no states");
}

/** Deleting takes one file; a second time is reported. */
void test_remove(const Scratch& scratch) {
    const fs::path folder = scratch / "remove";
    put(folder / "ABCD01-1.state", "x");
    put(folder / "ABCD01-1-before.state", "y");
    const States states(folder, "ABCD01");
    const SavedState first = states.list().front();
    std::string reason;
    check(States::remove(first, reason) && reason.empty(), "a state is deleted");
    check(states.list().size() == 1 && states.list().front().previous, "the state before stays");
    check(!States::remove(first, reason) && !reason.empty(), "a state that is gone is reported");
}

} // namespace

int main() {
    const Scratch scratch;
    test_list(scratch);
    test_remove(scratch);
    return test_finish("launcher states: ok");
}
