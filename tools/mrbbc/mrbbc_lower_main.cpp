// mrbbc_lower: prints the Path B IR module of an mruby 4.0 RITE file on stdout (tools/mrbbc/mrb_lower.hpp).
//
//   mrbbc_lower [--value=8|4|16] [--pointer=8|4] [--export-i64=NAME ...] program.rite > program.ir
//   mrbbc_lower --report-all program.rite
//
// --value is the layout of a register (mrb_lower.hpp, LowerOptions); the runtime is built with the same MRBBC_VALUE.
// --pointer=4 lowers for an ILP32 target (LowerOptions::pointer_bytes; the C emitter, scripts/pathb-c-emit.rb).
//
// --prune-uncalled[=strict] leaves out the bodies of the methods nothing can call (mrb_lower.hpp, LowerOptions); --keep-name
// and --keep-names=FILE (one name a line) add names the natives or the runtime call by name.
//
// --gems=GEM,... (the build's gems, with their dependencies) and --without-gem=GEM (a gem taken out, with the gems that depend
// on it) set the mrbgem layers (mrb_gems.hpp): the builtins and classes of a gem that is out raise NoMethodError and
// NameError in the program. --list-gems prints the gems those options keep, a removed one with a leading "-".
//
// Exit status: 0 with the IR written; 3 with "refused: ..." on stderr when the program uses something not lowered yet
// (nothing is written to stdout); 1 for a file that does not read (the reader's message on stderr); 2 for usage.
// --report-all writes no IR: it prints every refusal on stdout, one per line (mrb_lower.hpp, report_refusals), and on
// stderr the number of functions scanned and of those with a refusal; it exits 3 when there is any refusal, 0 when the
// program would lower.
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#include "mrb_gems.hpp"
#include "mrb_lower.hpp"
#include "mrb_rite.hpp"

int main(int argc, char **argv) {
  mrbbc::LowerOptions options;
  const char *path = nullptr;
  bool usage = false, report = false, list_gems = false;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--value=8" || arg == "--value=4" || arg == "--value=16") {
      options.value_bytes = std::stoi(arg.substr(8));
    } else if (arg == "--pointer=8" || arg == "--pointer=4") {
      options.pointer_bytes = std::stoi(arg.substr(10));
    } else if (arg == "--no-ic") {
      options.no_ic = true;
    } else if (arg == "--sym-ids") {
      options.sym_ids = true;
    } else if (arg == "--shared-dispatch") {
      options.shared_dispatch = true;
    } else if (arg == "--flat-dispatch") {
      options.flat_dispatch = true;
    } else if (arg == "--no-flt-inline") {
      options.no_flt_inline = true;
    } else if (arg == "--report-all") {
      report = true;
    } else if (arg.compare(0, 13, "--export-i64=") == 0) {
      options.i64_exports.push_back(arg.substr(13));
    } else if (arg.compare(0, 14, "--without-gem=") == 0) {
      options.without_gems.push_back(arg.substr(14));
    } else if (arg.compare(0, 7, "--gems=") == 0) {
      options.gems_set = true;
      std::string list = arg.substr(7);
      for (std::size_t at = 0; at <= list.size();) {
        const std::size_t comma = std::min(list.find(',', at), list.size());
        if (comma > at) options.gems.push_back(list.substr(at, comma - at));
        at = comma + 1;
      }
    } else if (arg == "--list-gems") {
      list_gems = true;
    } else if (arg == "--prune-uncalled" || arg == "--prune-uncalled=strict") {
      options.prune_uncalled = true;
      options.prune_strict = arg != "--prune-uncalled";
    } else if (arg.compare(0, 12, "--keep-name=") == 0) {
      options.keep_names.push_back(arg.substr(12));
    } else if (arg.compare(0, 13, "--keep-names=") == 0) {
      // one name per line
      std::ifstream names(arg.substr(13));
      if (!names) {
        std::fprintf(stderr, "%s: cannot open\n", arg.substr(13).c_str());
        return 1;
      }
      for (std::string line; std::getline(names, line);)
        if (!line.empty()) options.keep_names.push_back(line);
    } else if (arg.compare(0, 16, "--native-method=") == 0) {
      options.native_methods.push_back(arg.substr(16));
    } else if (path == nullptr && arg.compare(0, 2, "--") != 0) {
      path = argv[i];
    } else {
      usage = true;
    }
  }
  if (list_gems && !usage) {
    // the gems of the build the options describe, one per line, a removed one with a leading "-"
    try {
      for (const std::string &g : mrbbc::GemLayers(options.gems, options.gems_set, options.without_gems).listing())
        std::printf("%s\n", g.c_str());
    } catch (const std::exception &e) {
      std::fprintf(stderr, "%s\n", e.what());
      return 2;
    }
    return 0;
  }
  if (usage || path == nullptr) {
    std::fprintf(stderr, "usage: %s [--value=8|4|16] [--pointer=8|4] [--no-ic] [--shared-dispatch] [--flat-dispatch] [--no-flt-inline] [--sym-ids] [--export-i64=NAME ...] [--native-method=NAME ...] [--prune-uncalled[=strict]] [--keep-name=NAME ...] [--keep-names=FILE] [--gems=GEM,...] [--without-gem=GEM ...] [--report-all] program.rite\n"
                 "       %s [--gems=GEM,...] [--without-gem=GEM ...] --list-gems\n", argv[0], argv[0]);
    return 2;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "%s: cannot open\n", path);
    return 1;
  }
  std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  try {
    mrb::Module m = mrb::read_module(bytes.data(), bytes.size());
    mrbbc::kernel_calls_as_self_calls(m);
    if (report) {
      std::size_t functions = 0;
      const std::vector<std::string> lines = mrbbc::report_refusals(m, options, &functions);
      std::set<std::string> refused;
      for (const std::string &line : lines) {
        std::printf("%s\n", line.c_str());
        refused.insert(line.substr(0, line.find_first_of(" :")));
      }
      std::fprintf(stderr, "report: %zu refusals in %zu of %zu functions\n", lines.size(), refused.size(), functions);
      return lines.empty() ? 0 : 3;
    }
    std::string ir = mrbbc::lower_module(m, path, options);
    std::fwrite(ir.data(), 1, ir.size(), stdout);
  } catch (const mrbbc::Refused &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 3;
  } catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
  }
  return 0;
}
