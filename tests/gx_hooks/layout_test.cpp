// SPDX-License-Identifier: GPL-3.0-or-later
#include "gx_layout.hpp"
#include "test_util.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

/** Writes a file with the given text. */
void write_file(const std::string& path, const std::string& text) {
    std::ofstream out(path);
    out << text;
}

const char kGood[] = "# comment\n"
                     "gx_lib_lo = 0x1000   # trailing comment\n"
                     "gx_lib_hi = 0x2000\n"
                     "state_pointer_r2 = -0x40\n"
                     "z_offset_word = 0x10\n"
                     "z_scale_word = 0x14\n"
                     "texobj_mode0 = 0x21\n"
                     "texobj_mode1 = 0x22\n"
                     "texobj_image0 = 0x23\n"
                     "texobj_image3 = 0x24\n"
                     "texobj_format = 0x25\n"
                     "texobj_tlut = 0x26\n"
                     "texobj_flags = 0x27\n"
                     "light_color = 0x31\n"
                     "light_params = 0x32\n";

/** Returns kGood with one line replaced by another, or removed when the replacement is empty. */
std::string with(const std::string& key, const std::string& replacement) {
    std::string text = kGood;
    const size_t at = text.find(key);
    const size_t end = text.find('\n', at);
    text.replace(at, end - at + 1, replacement.empty() ? "" : replacement + "\n");
    return text;
}

} // namespace

int main() {
    const std::string path = (std::filesystem::temp_directory_path() / "gx_layout_test.tmp").string();
    gx_layout::Layout layout;
    std::string error;

    write_file(path, kGood);
    check(gx_layout::load(path.c_str(), &layout, &error), "a complete layout loads");
    check(layout.lib_lo == 0x1000 && layout.lib_hi == 0x2000, "library range read, trailing comment ignored");
    check(layout.state_pointer_r2 == -0x40, "negative values read");
    check(layout.texobj_flags == 0x27 && layout.texobj_image3 == 0x24, "texture object words read");
    check(layout.light_color == 0x31 && layout.light_params == 0x32, "light object words read");

    write_file(path, with("z_scale_word", ""));
    error.clear();
    check(!gx_layout::load(path.c_str(), &layout, &error), "a missing key fails");
    check(error.find("z_scale_word") != std::string::npos, "the error names the missing key");

    write_file(path, with("texobj_tlut", "texobj_tlut = banana"));
    error.clear();
    check(!gx_layout::load(path.c_str(), &layout, &error), "a key that is not a number fails");
    check(error.find("texobj_tlut") != std::string::npos, "the error names the bad key");

    write_file(path, with("texobj_mode0", "texobj_mode0 ="));
    check(!gx_layout::load(path.c_str(), &layout, &error), "an empty value fails");

    write_file(path, with("gx_lib_hi", "gx_lib_hi = 0x1000"));
    error.clear();
    check(!gx_layout::load(path.c_str(), &layout, &error), "an empty library range fails");

    write_file(path, with("gx_lib_hi", "gx_lib_hi = 0x100000000"));
    check(!gx_layout::load(path.c_str(), &layout, &error), "a library end past 32 bits fails");

    write_file(path, with("z_offset_word", "z_offset_word = -4"));
    error.clear();
    check(!gx_layout::load(path.c_str(), &layout, &error), "a negative word offset fails");
    check(error.find("z_offset_word") != std::string::npos, "the error names the out-of-range key");

    write_file(path, with("texobj_flags", "texobj_flags = 0x10000"));
    check(!gx_layout::load(path.c_str(), &layout, &error), "a word offset past 0xffff fails");

    write_file(path, with("state_pointer_r2", "state_pointer_r2 = -0x8001"));
    check(!gx_layout::load(path.c_str(), &layout, &error), "a state pointer displacement past 16 bits fails");

    write_file(path, with("state_pointer_r2", "state_pointer_r2 = 99999999999999999999"));
    check(!gx_layout::load(path.c_str(), &layout, &error), "a value that overflows 64 bits fails");

    write_file(path, kGood);
    check(gx_layout::load(path.c_str(), &layout, &error) && !layout.has_bp_sent_not && layout.replace.empty(),
          "the by-name keys are optional");

    write_file(path, std::string(kGood) + "bp_sent_not = 0x16\nbyname_replace = Alpha:0, Beta:1 ,Gamma:-,,\n");
    check(gx_layout::load(path.c_str(), &layout, &error), "a replace list loads");
    check(layout.has_bp_sent_not && layout.bp_sent_not == 0x16, "the flag offset is read");
    check(layout.replace.size() == 3 && layout.replace["Alpha"] == 0 && layout.replace["Beta"] == 1 &&
              layout.replace["Gamma"] == -1,
          "replace entries and their flag values are read, blanks skipped");

    write_file(path, std::string(kGood) + "bp_sent_not = 0x16\nbyname_replace = Alpha:0\n");
    check(gx_layout::load(path.c_str(), &layout, &error), "a second load succeeds");
    write_file(path, kGood);
    check(gx_layout::load(path.c_str(), &layout, &error) && layout.replace.empty() && !layout.has_bp_sent_not,
          "a later load without the keys clears them");

    write_file(path, std::string(kGood) + "bp_sent_not = 0x16\nbyname_replace = Alpha\n");
    error.clear();
    check(!gx_layout::load(path.c_str(), &layout, &error), "an entry without a value fails");
    check(error.find("Alpha") != std::string::npos, "the error names the entry");

    write_file(path, std::string(kGood) + "bp_sent_not = 0x16\nbyname_replace = Alpha:2\n");
    check(!gx_layout::load(path.c_str(), &layout, &error), "an entry with another value fails");

    write_file(path, std::string(kGood) + "bp_sent_not = 0x16\nbyname_replace = Alpha:0, Alpha:-\n");
    check(!gx_layout::load(path.c_str(), &layout, &error), "a name listed twice fails");

    write_file(path, std::string(kGood) + "byname_replace = Alpha:-\n");
    check(gx_layout::load(path.c_str(), &layout, &error), "a '-' entry needs no flag offset");

    write_file(path, std::string(kGood) + "byname_replace = Alpha:1\n");
    error.clear();
    check(!gx_layout::load(path.c_str(), &layout, &error), "a 0/1 entry without bp_sent_not fails");
    check(error.find("bp_sent_not") != std::string::npos, "the error names the missing key");

    write_file(path, std::string(kGood) + "bp_sent_not = 0x10000\n");
    check(!gx_layout::load(path.c_str(), &layout, &error), "a flag offset past 0xffff fails");

    write_file(path, std::string(kGood) + "bp_sent_not = x\n");
    check(!gx_layout::load(path.c_str(), &layout, &error), "a flag offset that is not a number fails");

    bool has = false;
    uint32_t offset = 0;
    write_file(path, "bp_sent_not = 0x16 # alone, no other key\n");
    check(gx_layout::load_bp_sent_not(path.c_str(), &has, &offset, &error) && has && offset == 0x16,
          "the flag offset is read alone from an otherwise incomplete layout");

    write_file(path, kGood);
    check(gx_layout::load_bp_sent_not(path.c_str(), &has, &offset, &error) && !has, "an absent flag offset is not one");

    write_file(path, "bp_sent_not = 0x10000\n");
    error.clear();
    check(!gx_layout::load_bp_sent_not(path.c_str(), &has, &offset, &error) && !has &&
              error.find("bp_sent_not") != std::string::npos,
          "a bad flag offset read alone fails and is named");

    check(!gx_layout::load_bp_sent_not((path + ".absent").c_str(), &has, &offset, &error) && !has,
          "a missing layout file has no flag offset");

    write_file(path, std::string(kGood) + "dirty_state = 0x2a4\ndirty_vat = 0x2a0\n");
    check(gx_layout::load(path.c_str(), &layout, &error) && layout.has_dirty_state && layout.dirty_state == 0x2a4 &&
              layout.has_dirty_vat && layout.dirty_vat == 0x2a0,
          "the dirty-word offsets are read");

    write_file(path, std::string(kGood));
    check(gx_layout::load(path.c_str(), &layout, &error) && !layout.has_dirty_state && !layout.has_dirty_vat,
          "the dirty-word offsets are optional and reset on a second load");

    write_file(path, std::string(kGood) + "dirty_vat = 0x10000\n");
    check(!gx_layout::load(path.c_str(), &layout, &error) && error.find("dirty_vat") != std::string::npos,
          "a dirty-word offset past 0xffff fails and is named");

    const std::string tlut = "tlut_callback_word = 0x123\ntlut_regions = 0x84\ntlut_region_size = 0x2c\n"
                             "tlut_region_count = 7\ntlut_region_register = 0x28\n";
    write_file(path, std::string(kGood) + tlut);
    check(gx_layout::load(path.c_str(), &layout, &error) && layout.has_tlut_regions &&
              layout.tlut_callback_word == 0x123 && layout.tlut_regions == 0x84 && layout.tlut_region_size == 0x2c &&
              layout.tlut_region_count == 7 && layout.tlut_region_register == 0x28,
          "the TLUT region keys are read");

    write_file(path, std::string(kGood));
    check(gx_layout::load(path.c_str(), &layout, &error) && !layout.has_tlut_regions,
          "the TLUT region keys are optional and reset on a second load");

    write_file(path, std::string(kGood) + "tlut_regions = 0x84\n");
    check(!gx_layout::load(path.c_str(), &layout, &error) && error.find("TLUT region keys") != std::string::npos,
          "a partial set of TLUT region keys fails");

    write_file(path, std::string(kGood) + "tlut_callback_word = 0x123\ntlut_regions = 0x84\ntlut_region_size = 0\n"
                                          "tlut_region_count = 7\ntlut_region_register = 0x28\n");
    check(!gx_layout::load(path.c_str(), &layout, &error), "a TLUT region size of 0 fails");

    write_file(path, std::string(kGood) + "tlut_callback_word = 0x123\ntlut_regions = 0x84\ntlut_region_size = 0x2c\n"
                                          "tlut_region_count = 7\ntlut_region_register = 0x29\n");
    check(!gx_layout::load(path.c_str(), &layout, &error) && error.find("TLUT region keys") != std::string::npos,
          "a TLUT register word that ends past the region fails");

    const std::string fifo = "fifo_object_size = 0x30\nfifo_base = 4\nfifo_size = 0xc\nfifo_read = 0x20\n"
                             "fifo_write = 0x24\nfifo_count = 0x28\n";
    write_file(path, std::string(kGood) + fifo);
    check(gx_layout::load(path.c_str(), &layout, &error) && layout.has_fifo && layout.fifo_object_size == 0x30 &&
              layout.fifo_base == 4 && layout.fifo_size == 0xc && layout.fifo_read == 0x20 &&
              layout.fifo_write == 0x24 && layout.fifo_count == 0x28,
          "the FIFO object keys are read");

    write_file(path, std::string(kGood));
    check(gx_layout::load(path.c_str(), &layout, &error) && !layout.has_fifo,
          "the FIFO object keys are optional and reset on a second load");

    write_file(path, std::string(kGood) + "fifo_read = 0x20\n");
    check(!gx_layout::load(path.c_str(), &layout, &error) && error.find("FIFO object keys") != std::string::npos,
          "a partial set of FIFO object keys fails");

    write_file(path, std::string(kGood) + "fifo_object_size = 0x30\nfifo_base = 4\nfifo_size = 0xc\nfifo_read = 0x20\n"
                                          "fifo_write = 0x24\nfifo_count = 0x2d\n");
    check(!gx_layout::load(path.c_str(), &layout, &error) && error.find("FIFO object keys") != std::string::npos,
          "a FIFO word that ends past the object fails");

    write_file(path, std::string(kGood) + "fifo_object_size = 0x30\nfifo_base = 4\nfifo_size = 0xc\nfifo_read = 0x21\n"
                                          "fifo_write = 0x24\nfifo_count = 0x28\n");
    check(!gx_layout::load(path.c_str(), &layout, &error), "an unaligned FIFO word fails");

    write_file(path, std::string(kGood) + "fifo_object_size = 0x44\nfifo_base = 4\nfifo_size = 0xc\nfifo_read = 0x20\n"
                                          "fifo_write = 0x24\nfifo_count = 0x28\n");
    check(!gx_layout::load(path.c_str(), &layout, &error), "a FIFO object above 64 bytes fails");

    const std::string mode = "rm_tv_mode = 0x10\nrm_fb_width = 0x22\nrm_efb_height = 0x30\n";
    write_file(path, std::string(kGood) + mode);
    check(gx_layout::load(path.c_str(), &layout, &error) && layout.has_render_mode && layout.rm_tv_mode == 0x10 &&
              layout.rm_fb_width == 0x22 && layout.rm_efb_height == 0x30,
          "the render mode keys are read");

    write_file(path, std::string(kGood));
    check(gx_layout::load(path.c_str(), &layout, &error) && !layout.has_render_mode,
          "the render mode keys are optional and reset on a second load");

    write_file(path, std::string(kGood) + "rm_fb_width = 0x22\n");
    check(!gx_layout::load(path.c_str(), &layout, &error) && error.find("render mode keys") != std::string::npos,
          "a partial set of render mode keys fails");

    write_file(path, std::string(kGood) + "rm_tv_mode = 0x12\nrm_fb_width = 0x22\nrm_efb_height = 0x30\n");
    check(!gx_layout::load(path.c_str(), &layout, &error), "an unaligned TV mode word fails");

    write_file(path, std::string(kGood) + "rm_tv_mode = 0x10\nrm_fb_width = 0x23\nrm_efb_height = 0x30\n");
    check(!gx_layout::load(path.c_str(), &layout, &error), "an odd width offset fails");

    write_file(path, std::string(kGood) + "rm_tv_mode = 0x10\nrm_fb_width = 0x22\nrm_efb_height = 0x31\n");
    check(!gx_layout::load(path.c_str(), &layout, &error), "an odd height offset fails");

    uint32_t tv = 7;
    uint32_t width = 7;
    uint32_t height = 7;
    write_file(path, "rm_tv_mode = 0x10\nrm_fb_width = 0x22\nrm_efb_height = 0x30\n");
    check(gx_layout::load_render_mode(path.c_str(), &tv, &width, &height, &error) && tv == 0x10 && width == 0x22 &&
              height == 0x30,
          "the render mode keys load alone, whatever the other keys");
    write_file(path, "rm_tv_mode = 0x10\nrm_fb_width = 0x22\n");
    error.clear();
    check(!gx_layout::load_render_mode(path.c_str(), &tv, &width, &height, &error) && !error.empty() && tv == 0x10,
          "two render mode keys fail and leave the outputs");
    write_file(path, "rm_tv_mode = 0x12\nrm_fb_width = 0x22\nrm_efb_height = 0x30\n");
    check(!gx_layout::load_render_mode(path.c_str(), &tv, &width, &height, &error),
          "a misaligned TV mode offset fails");
    write_file(path, "rm_tv_mode = 0x10\nrm_fb_width = 0x23\nrm_efb_height = 0x30\n");
    check(!gx_layout::load_render_mode(path.c_str(), &tv, &width, &height, &error), "an odd width offset fails");
    write_file(path, "rm_tv_mode = 0x10\nrm_fb_width = 0x22\nrm_efb_height = 0x10000\n");
    check(!gx_layout::load_render_mode(path.c_str(), &tv, &width, &height, &error), "an offset above 0xffff fails");
    write_file(path, kGood);
    error.clear();
    check(!gx_layout::load_render_mode(path.c_str(), &tv, &width, &height, &error) &&
              error.find("no render mode keys") != std::string::npos,
          "a layout with no render mode keys says so");
    std::filesystem::remove(path);
    check(!gx_layout::load_render_mode(path.c_str(), &tv, &width, &height, &error), "a missing layout file fails");

    write_file(path, std::string(kGood) + "dirty_state = -4\n");
    check(!gx_layout::load(path.c_str(), &layout, &error) && error.find("dirty_state") != std::string::npos,
          "a negative dirty-word offset fails and is named");

    std::filesystem::remove(path);
    check(!gx_layout::load(path.c_str(), &layout, &error), "a missing file fails");

    write_file(path, "# header\n00001000 0x20 Alpha\n00002000 0x30 Beta\n00002000 30 -\n00005000 8 Gamma\n00005000 8 "
                     "-\n00006000 8 Delta\nzzz 4 Bad\n100000000 4 "
                     "Big\n\nshort\n00004000 8 Alpha\n");
    std::map<std::string, uint32_t> functions;
    check(gx_layout::load_addresses(path.c_str(), &functions), "a map file loads");
    check(functions.size() == 2 && functions["Delta"] == 0x6000, "names and addresses are read");
    check(functions["Alpha"] == 0x4000, "a name listed twice keeps its last address");
    check(!functions.count("Beta") && !functions.count("Gamma"), "a removal row drops the names at its address");
    check(!functions.count("Bad") && !functions.count("Big") && !functions.count("-"),
          "removal entries, comments, bad or wide addresses and short lines are skipped");
    std::filesystem::remove(path);
    check(!gx_layout::load_addresses(path.c_str(), &functions), "a missing map file fails");

    const std::set<std::string> list = gx_layout::split_names(" One, ,Two ,,One");
    check(list.size() == 2 && list.count("One") && list.count("Two"), "a name list is split and deduplicated");
    check(gx_layout::split_names(nullptr).empty() && gx_layout::split_names("").empty(), "an empty list has no names");

    return test_finish("gx layout tests passed");
}
