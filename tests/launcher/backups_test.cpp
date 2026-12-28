// SPDX-License-Identifier: GPL-3.0-or-later
#include "backups.hpp"
#include "scratch.hpp"
#include "test_util.h"

#include <algorithm>
#include <unistd.h>

using namespace launcher;
namespace fs = std::filesystem;

namespace {

/** The number of copies of one kind. */
std::size_t count(const Backups& backups, CopyKind kind) {
    const std::vector<SaveCopy> copies = backups.list();
    return static_cast<std::size_t>(
        std::count_if(copies.begin(), copies.end(), [&](const SaveCopy& copy) { return copy.kind == kind; }));
}

/** The folders and files in a folder. */
std::size_t entries(const fs::path& folder) {
    return static_cast<std::size_t>(std::distance(fs::directory_iterator(folder), fs::directory_iterator()));
}

/** No save, a first copy, an unchanged save, and a manual copy of a save that has an automatic one. */
void test_make(const Scratch& scratch) {
    const fs::path save = scratch / "make/title/data";
    Backups backups(save, scratch / "make/backups");
    check(backups.make(CopyKind::Automatic, 10) == BackupResult::NoSave, "no save folder");
    Backups nowhere({}, {});
    check(nowhere.make(CopyKind::Manual, 10) == BackupResult::NoSave && nowhere.list().empty(), "no save storage");
    fs::create_directories(save);
    check(backups.make(CopyKind::Automatic, 10) == BackupResult::NoSave, "an empty save folder");
    put(save / "one", "first");
    put(save / "sub/two", std::string(5000, 'x'));
    fs::permissions(save / "sub", fs::perms::owner_all);
    check(backups.make(CopyKind::Automatic, 10) == BackupResult::Done, "a first copy");
    check(backups.make(CopyKind::Automatic, 10) == BackupResult::Unchanged, "an unchanged save makes none");
    check(backups.make(CopyKind::Manual, 10) == BackupResult::Done, "a manual copy is made all the same");
    check(backups.make(CopyKind::Manual, 10) == BackupResult::Unchanged, "but only once");
    check(backups.make(CopyKind::Automatic, 10) == BackupResult::Unchanged, "a manual copy counts for the launcher");
    const std::vector<SaveCopy> copies = backups.list();
    check(copies.size() == 2 && copies[0].bytes == 5005, "two copies with their size");
    const fs::path copy = backups.folder() / copies[1].name;
    check(get(copy / "one") == "first" && get(copy / "sub/two").size() == 5000, "the content is the same");
    check(fs::status(copy / "sub").permissions() == fs::perms::owner_all, "the permissions are the same");
    check(copies[0].time.size() == 19 && copies[0].time[10] == ' ', "the time is readable");
}

/** Only automatic copies beyond the number to keep go, the oldest first. */
void test_prune(const Scratch& scratch) {
    const fs::path save = scratch / "prune/title/data";
    Backups backups(save, scratch / "prune/backups");
    put(save / "file", "manual");
    check(backups.make(CopyKind::Manual, 3) == BackupResult::Done, "a manual copy");
    put(backups.folder() / "notes/mine", "x");
    for (int i = 0; i < 6; i++) {
        put(save / "file", "state " + std::to_string(i));
        check(backups.make(CopyKind::Automatic, 3) == BackupResult::Done, "a changed save makes a copy");
    }
    check(count(backups, CopyKind::Automatic) == 3 && count(backups, CopyKind::Manual) == 1, "three and one remain");
    check(get(backups.folder() / backups.list().front().name / "file") == "state 5", "the newest is first");
    check(fs::exists(backups.folder() / "notes/mine"), "other folders stay");
}

/** With a clock that is behind the copies, a new copy is still the newest and is never the one removed. */
void test_clock_set_back(const Scratch& scratch) {
    const fs::path save = scratch / "clock/title/data";
    Backups backups(save, scratch / "clock/backups");
    put(backups.folder() / "20990101-000000-98-auto/file", "future 1");
    put(backups.folder() / "20990101-000000-99-auto/file", "future 2");
    put(save / "file", "now");
    check(backups.make(CopyKind::Automatic, 2) == BackupResult::Done, "a copy is made");
    std::vector<SaveCopy> copies = backups.list();
    check(copies.size() == 2 && copies[0].name == "20990101-000001-00-auto", "its name follows the newest");
    check(get(backups.folder() / copies[0].name / "file") == "now", "it is the newest");
    check(backups.make(CopyKind::Automatic, 2) == BackupResult::Unchanged, "and is compared with first");
    put(save / "file", "later");
    const std::string restored = copies[1].name;
    check(backups.restore(restored, 2) == BackupResult::Done && get(save / "file") == "future 2", "restored");
    copies = backups.list();
    check(copies.size() == 3 && get(backups.folder() / copies[0].name / "file") == "later", "the save before is kept");
    check(copies[2].name == restored, "and so is the restored copy");
}

/** A save that cannot be read or holds a link makes no copy and removes none. */
void test_unreadable(const Scratch& scratch) {
    const fs::path save = scratch / "unreadable/title/data";
    Backups backups(save, scratch / "unreadable/backups");
    put(save / "file", "good");
    check(backups.make(CopyKind::Automatic, 1) == BackupResult::Done, "a good copy");
    fs::create_symlink("/etc/hostname", save / "link");
    check(backups.make(CopyKind::Automatic, 1) == BackupResult::Failed && !backups.error().empty(),
          "a link is refused");
    fs::remove(save / "link");
    if (geteuid() != 0) {
        put(save / "file", "changed");
        fs::permissions(save / "file", fs::perms::none);
        check(backups.make(CopyKind::Automatic, 1) == BackupResult::Failed, "an unreadable file");
        fs::permissions(save / "file", fs::perms::owner_read | fs::perms::owner_write);
    }
    check(entries(backups.folder()) == 1, "the good copy is the only thing there");
}

/** What an interrupted copy left behind is never listed and goes with the next copy. */
void test_interrupted(const Scratch& scratch) {
    const fs::path save = scratch / "interrupted/title/data";
    Backups backups(save, scratch / "interrupted/backups");
    put(backups.folder() / ".partial-20200101-000000/file", "half");
    put(save / "file", "whole");
    check(backups.list().empty(), "half a copy is not listed");
    check(backups.make(CopyKind::Automatic, 10) == BackupResult::Done, "the next copy works");
    check(entries(backups.folder()) == 1, "half a copy is removed");
}

/** Restoring brings the copy back, keeps the present save as a copy, and works for the oldest copy and no save. */
void test_restore(const Scratch& scratch) {
    const fs::path save = scratch / "restore/title/data";
    Backups backups(save, scratch / "restore/backups");
    put(save / "file", "old");
    put(save / "gone later", "x");
    backups.make(CopyKind::Automatic, 1);
    const std::string old = backups.list().front().name;
    fs::remove(save / "gone later");
    put(save / "file", "new");
    put(save / "extra", "x");
    check(backups.restore(old, 1) == BackupResult::Done, "the oldest copy is restored");
    check(get(save / "file") == "old" && fs::exists(save / "gone later") && !fs::exists(save / "extra"),
          "the save is exactly the copy");
    check(entries(save.parent_path()) == 1, "nothing is left beside the save");
    const std::vector<SaveCopy> copies = backups.list();
    check(copies.size() == 2 && get(backups.folder() / copies[0].name / "file") == "new", "the save before is a copy");
    check(copies[1].name == old, "the restored copy stays, although the list was full");
    fs::remove_all(save);
    check(backups.restore(copies[0].name, 1) == BackupResult::Done && get(save / "file") == "new", "without a save");
}

/** A restore that fails leaves the save alone. */
void test_restore_failure(const Scratch& scratch) {
    const fs::path save = scratch / "failure/title/data";
    Backups backups(save, scratch / "failure/backups");
    put(save / "file", "old");
    backups.make(CopyKind::Automatic, 10);
    const std::string old = backups.list().front().name;
    put(save / "file", "new");
    for (const char* name : {"", "..", "../title", "20200101-000000-00-auto", "nothing"})
        check(backups.restore(name, 10) == BackupResult::Failed, "an unknown copy");
    fs::create_symlink("/etc/hostname", save / "link");
    check(backups.restore(old, 10) == BackupResult::Failed, "the present save cannot be copied first");
    fs::remove(save / "link");
    fs::create_symlink("/etc/hostname", backups.folder() / old / "link");
    check(backups.restore(old, 10) == BackupResult::Failed, "a damaged copy");
    check(get(save / "file") == "new" && entries(save.parent_path()) == 1, "the save is as it was");
    check(backups.list().size() == 1, "no copy was made or removed");
    check(backups.make(CopyKind::Automatic, 10) == BackupResult::Done, "a damaged copy does not stop new ones");
}

} // namespace

int main() {
    const Scratch scratch;
    test_make(scratch);
    test_prune(scratch);
    test_clock_set_back(scratch);
    test_unreadable(scratch);
    test_interrupted(scratch);
    test_restore(scratch);
    test_restore_failure(scratch);
    return test_finish("launcher backups: ok");
}
