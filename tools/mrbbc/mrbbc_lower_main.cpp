// mrbbc_lower: prints the Path B IR module of an mruby 4.0 RITE file on stdout
// (tools/mrbbc/mrb_lower.hpp).
//
//   mrbbc_lower [--closed-requires] [--value=8|4|16] [--pointer=8|4] [--export-i64=NAME ...]
//   program.rite > program.ir mrbbc_lower --report-all program.rite
//
// --value is the layout of a register (mrb_lower.hpp, LowerOptions); the
// runtime is built with the same MRBBC_VALUE.
// --pointer=4 lowers for an ILP32 target (LowerOptions::pointer_bytes; the C
// emitter, scripts/pathb-c-emit.rb).
//
// --prune-uncalled[=strict] leaves out the bodies of the methods nothing can
// call (mrb_lower.hpp, LowerOptions); it is the default when an --entry-point
// is given (--no-prune-uncalled turns it off). --keep-name and --keep-names=FILE
// (one name a line) add names the natives or the runtime call by name.
//
// --module=METHOD_BASE,BLOCK_BASE lowers an open-world module, one of several
// loaded into one runtime (nfcast-rb's World; LowerOptions::module_mode);
// --native-method=NAME and --native-methods=FILE (one name a line) name the
// methods defined outside the module (by the modules before it, or in C), which
// its sends look up at run time.
//
// --gems=GEM,... (the build's gems, with their dependencies) and
// --without-gem=GEM (a gem taken out, with the gems that depend on it) set the
// mrbgem layers (mrb_gems.hpp): the builtins and classes of a gem that is out
// raise NoMethodError and NameError in the program. --list-gems prints the gems
// those options keep, a removed one with a leading "-".
// --unused-gems program.rite prints the gems of those options the program can
// leave out, one per line (mrb_lower.hpp, unused_gems; with the reason on
// stderr when it may name any method); --without-unused-gems takes them out,
// for the lowering and for --list-gems given the program.
//
// --world-enter makes each method body report its start to the runtime, so that
// the compiled program can take the world image at its entry
// (docs/notes/mrbbc-world-image.md): MRBBC_WORLD_IMAGE=FILE
// MRBBC_WORLD_DUMP_AT=ENTRY ./program.
//
// --trace-reflection makes each reflective call site of a method body report
// the names it is called with (the world dump's reflective_sites;
// docs/notes/mrbbc-world-dump.md).
//
// --dump-layer=LAYER prints one layer of the world dump
// (docs/notes/mrbbc-world-dump.md) as JSON: "core" (the classes and methods of
// mruby's core) or a gem (the classes and methods it adds, and the gems it
// depends on), from the gem table. The layers under a program's app layer (the
// dump its run writes) are the core and the gems of its build (--list-gems).
//
// Exit status: 0 with the IR written; 3 with "refused: ..." on stderr when the
// program uses something not lowered yet (nothing is written to stdout); 1 for
// a file that does not read (the reader's message on stderr); 2 for usage.
// --report-all writes no IR: it prints every refusal on stdout, one per line
// (mrb_lower.hpp, report_refusals), and on stderr the number of functions
// scanned and of those with a refusal; it exits 3 when there is any refusal, 0
// when the program would lower.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "mrb_gems.hpp"
#include "mrb_lower.hpp"
#include "mrb_rite.hpp"

namespace {

void json_str(std::string& out, const char* s) {
  out += '"';
  for (; *s; ++s) {
    if (*s == '"' || *s == '\\')
      out += '\\';
    out += *s;
  }
  out += '"';
}

// --dump-layer: one layer of the gem table as JSON (the world dump's layers
// under the app's). Exit 2 for an unknown layer.
int dump_gem_layer(const std::string& layer) {
  using namespace mrbbc::gem_table;
  const int ngems = static_cast<int>(sizeof kGemSpecs / sizeof kGemSpecs[0]);
  int gem = -2;
  if (layer == "core")
    gem = -1;
  for (int g = 0; g < ngems; ++g) {
    const std::string name = kGemSpecs[g].name;
    if (layer == name || "mruby-" + layer == name)
      gem = g;
  }
  if (gem == -2) {
    std::fprintf(stderr, "unknown layer %s (core or a gem of --list-gems)\n",
                 layer.c_str());
    return 2;
  }
  std::set<std::string> gem_classes, classes;
  for (const GemClass& c : kGemClasses) {
    gem_classes.insert(c.name);
    if (c.gem == gem)
      classes.insert(c.name);
  }
  if (gem < 0) {
    // the core's classes: those of the ancestor table that no gem defines
    for (const GemAncestors& a : kGemAncestors) {
      if (!gem_classes.count(a.owner))
        classes.insert(a.owner);
    }
  }
  std::string out = "{\"format\":1,\"kind\":\"mrbbc-world\",\"layer\":";
  json_str(out, gem < 0 ? "core" : kGemSpecs[gem].name);
  out += ",\"deps\":[";
  if (gem >= 0) {
    std::istringstream deps(kGemSpecs[gem].deps);
    std::string d;
    bool first = true;
    while (deps >> d) {
      if (!first)
        out += ',';
      first = false;
      json_str(out, d.c_str());
    }
  }
  out += "],\n\"classes\":[";
  bool first = true;
  for (const std::string& c : classes) {
    const GemAncestors* anc = nullptr;
    for (const GemAncestors& a : kGemAncestors) {
      if (c == a.owner)
        anc = &a;
    }
    out += first ? "\n " : ",\n ";
    first = false;
    out += "{\"name\":";
    json_str(out, c.c_str());
    out += ",\"kind\":";
    json_str(out, anc != nullptr && anc->module ? "module" : "class");
    out += ",\"ancestors\":[";
    if (anc != nullptr) {
      std::istringstream chain(anc->chain);
      std::string a;
      bool f = true;
      while (chain >> a) {
        if (!f)
          out += ',';
        f = false;
        json_str(out, a.c_str());
      }
    }
    out += "]}";
  }
  out += "],\n\"methods\":[";
  first = true;
  for (const GemMethod& m : kGemMethods) {
    if (m.gem != gem)
      continue;
    out += first ? "\n " : ",\n ";
    first = false;
    out += "{\"owner\":";
    json_str(out, m.owner);
    out += ",\"name\":";
    json_str(out, m.name);
    out += m.singleton ? ",\"singleton\":true}" : ",\"singleton\":false}";
  }
  out += "]}\n";
  const std::size_t out_size =
      out.size();  // before data(): its exclusive loan of out conflicts with a
                   // later size()
  std::fwrite(out.data(), 1, out_size, stdout);
  return 0;
}

// The table of gen_typed_natives.rb: owner, method, symbol, params
// (comma-separated C types, empty for none); '#' lines are comments. A
// duplicate owner and method is an error (the generator refuses it too).
bool read_typed_natives(const std::string& file,
                        std::vector<mrbbc::TypedNative>& out,
                        std::string& error) {
  std::ifstream in(file);
  if (!in) {
    error = file + ": cannot open";
    return false;
  }
  std::set<std::pair<std::string, std::string>> seen;
  for (std::string line; std::getline(in, line);) {
    if (line.empty() || line[0] == '#')
      continue;
    std::vector<std::string> cols;
    for (std::size_t at = 0;;) {
      const std::size_t tab = line.find('\t', at);
      cols.push_back(line.substr(
          at, tab == std::string::npos ? std::string::npos : tab - at));
      if (tab == std::string::npos)
        break;
      at = tab + 1;
    }
    if (cols.size() != 4 || cols[2].empty()) {
      error =
          file +
          ": a row needs owner, method, symbol and params (tab-separated): " +
          line;
      return false;
    }
    mrbbc::TypedNative t;
    t.owner = cols[0];
    t.method = cols[1];
    t.symbol = cols[2];
    for (std::size_t at = 0; at < cols[3].size();) {
      const std::size_t comma = std::min(cols[3].find(',', at), cols[3].size());
      t.params.push_back(cols[3].substr(at, comma - at));
      const std::string& type = t.params.back();
      if (type != "int64_t" && type != "double" && type != "bool") {
        error = file + ": " + t.owner + "#" + t.method + ": parameter type " +
                type + " is not int64_t, double or bool";
        return false;
      }
      at = comma + 1;
    }
    if (!seen.insert({t.owner, t.method}).second) {
      error = file + ": " + t.owner + "#" + t.method + " is declared twice";
      return false;
    }
    out.push_back(std::move(t));
  }
  return true;
}

// The table of gen_names.rb --table: owner, method, symbol, arity, visibility, params (tab-separated); '#' lines are comments.
// The symbol is a C identifier (nfcx_shim_<symbol> is the direct entry), the arity a fixed count (-1 for a variable one, which
// is read and never called directly), the visibility public, private or protected, and the params "-" (no type information)
// or the parameter types, one per argument (int64_t, double or bool; empty for none). A duplicate owner and method is an error.
bool read_untyped_natives(const std::string& file,
                          std::vector<mrbbc::UntypedNative>& out,
                          std::string& error) {
  std::ifstream in(file);
  if (!in) {
    error = file + ": cannot open";
    return false;
  }
  std::set<std::tuple<std::string, std::string, int>> seen;
  for (std::string line; std::getline(in, line);) {
    if (line.empty() || line[0] == '#')
      continue;
    std::vector<std::string> cols;
    for (std::size_t at = 0;;) {
      const std::size_t tab = line.find('\t', at);
      cols.push_back(line.substr(
          at, tab == std::string::npos ? std::string::npos : tab - at));
      if (tab == std::string::npos)
        break;
      at = tab + 1;
    }
    if (cols.size() != 6 || cols[0].empty() || cols[1].empty() ||
        cols[2].empty()) {
      error = file +
              ": a row needs owner, method, symbol, arity, visibility and "
              "params (tab-separated): " +
              line;
      return false;
    }
    mrbbc::UntypedNative u;
    u.owner = cols[0];
    u.method = cols[1];
    u.symbol = cols[2];
    for (const char ch : u.symbol) {
      if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_')) {
        error = file + ": " + u.owner + "#" + u.method + ": symbol " +
                u.symbol + " is not a C identifier";
        return false;
      }
    }
    const std::string digits = cols[3][0] == '-' ? cols[3].substr(1) : cols[3];
    if (digits.empty() || digits.size() > 6 ||
        digits.find_first_not_of("0123456789") != std::string::npos) {
      error = file + ": " + u.owner + "#" + u.method + ": arity " + cols[3] +
              " is not a number";
      return false;
    }
    u.arity = std::stoi(cols[3]);
    if (cols[4] != "public" && cols[4] != "private" && cols[4] != "protected") {
      error = file + ": " + u.owner + "#" + u.method + ": visibility " +
              cols[4] + " is not public, private or protected";
      return false;
    }
    u.visibility = cols[4];
    if (cols[5] != "-") {
      // a typed row: one parameter type per argument, each one the typed shim's
      u.typed = true;
      std::stringstream types(cols[5]);
      for (std::string type; std::getline(types, type, ',');) {
        if (type != "int64_t" && type != "double" && type != "bool") {
          error = file + ": " + u.owner + "#" + u.method + ": parameter type " +
                  type + " is not int64_t, double or bool";
          return false;
        }
        u.params.push_back(type);
      }
      const bool trailing = !cols[5].empty() && cols[5].back() == ',';
      if (trailing || u.arity < 0 ||
          u.params.size() != static_cast<std::size_t>(u.arity)) {
        error = file + ": " + u.owner + "#" + u.method + ": params " +
                cols[5] + " do not give one type per argument (arity " +
                cols[3] + ")";
        return false;
      }
    }
    if (!seen.insert({u.owner, u.method, u.arity}).second) {
      error = file + ": " + u.owner + "#" + u.method + " (arity " + cols[3] +
              ") is declared twice";
      return false;
    }
    out.push_back(std::move(u));
  }
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  mrbbc::LowerOptions options;
  const char* path = nullptr;
  bool usage = false, report = false, owners_only = false, report_facts = false,
       list_gems = false, unused_gems = false, without_unused = false;
  std::string dump_layer;
  bool no_prune = false;  // --no-prune-uncalled
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--value=8" || arg == "--value=4" || arg == "--value=16") {
      options.value_bytes = std::stoi(arg.substr(8));
    } else if (arg == "--pointer=8" || arg == "--pointer=4") {
      options.pointer_bytes = std::stoi(arg.substr(10));
    } else if (arg.rfind("--closed-host=", 0) == 0) {
      options.closed_host = arg.substr(14);
    } else if (arg.rfind("--closed-native=", 0) == 0) {
      options.closed_native = arg.substr(16);
    } else if (arg == "--closed-consts") {
      options.closed_consts = true;  // (the default; kept so existing command lines still work)
    } else if (arg == "--no-closed-consts") {
      options.closed_consts = false;
    } else if (arg == "--static-const") {
      options.static_const = true;  // (the default; kept so existing command lines still work)
    } else if (arg == "--no-static-const") {
      options.static_const = false;
    } else if (arg.rfind("--static-const-only=", 0) == 0) {
      options.static_const_only = arg.substr(20);
    } else if (arg.rfind("--static-const-list=", 0) == 0) {
      options.static_const_list = arg.substr(20);
    } else if (arg == "--static-const-report") {
      options.static_const_report = true;
    } else if (arg == "--closed-requires") {
      // every file a require names is compiled in (a list of sources): a require loads nothing the program lacks (MRBBC_CLOSED_REQUIRES)
      setenv("MRBBC_CLOSED_REQUIRES", "1", 1);
    } else if (arg == "--no-ic") {
      options.no_ic = true;
    } else if (arg.rfind("--call-error-bytes=", 0) == 0) {
      options.call_error_bytes = std::stoi(arg.substr(19));
    } else if (arg == "--gc-split") {
      options.gc_split = true;
    } else if (arg.rfind("--max-depth=", 0) == 0) {
      options.max_depth = std::stol(arg.substr(12));
    } else if (arg == "--rc-counts") {
      options.rc_counts = true;
    } else if (arg == "--rc-heap-counts") {
      options.rc_heap_counts = true;
    } else if (arg == "--no-live-roots") {
      options.live_roots = false;
    } else if (arg == "--no-frame-dead") {
      options.frame_dead = false;
    } else if (arg == "--no-slow-rare") {
      options.slow_rare = false;
    } else if (arg == "--no-accessor-cell") {
      options.accessor_cell = false;
    } else if (arg == "--no-jump-thread") {
      options.jump_thread = false;
    } else if (arg == "--no-kw-rebuild-elide") {
      options.kw_rebuild_elide = false;
    } else if (arg == "--no-cmp-direct") {
      options.cmp_direct = false;
    } else if (arg == "--no-ver-loops") {
      options.ver_loops = false;
    } else if (arg == "--no-vec-loops") {
      options.vec_loops = false;
    } else if (arg == "--no-ver-regions") {
      options.ver_regions = false;
    } else if (arg == "--no-ver-kernel") {
      options.ver_kernel = false;
    } else if (arg == "--no-ver-hoist") {
      options.ver_hoist = false;
    } else if (arg == "--sym-ids") {
      options.sym_ids = true;
      options.strip_symtab = false;
      options.no_sym_names = false;
    } else if (arg == "--strip-symtab") {
      options.sym_ids = true;
      options.strip_symtab = true;
      options.no_sym_names = false;
    } else if (arg == "--sym-names") {
      options.sym_ids = true;
      options.strip_symtab = false;
      options.no_sym_names = false;
    } else if (arg == "--no-sym-names") {
      options.sym_ids = true;
      options.strip_symtab = true;
      options.no_sym_names = true;
    } else if (arg == "--no-private-names") {
      options.private_names = false;
    } else if (arg == "--no-enumerable-mixin") {
      options.enumerable_mixin = false;
    } else if (arg == "--literal-respond-to") {
      options.literal_respond_to = true;
    } else if (arg == "--no-symtab") {
      options.sym_ids = false;
      options.strip_symtab = false;
      options.no_sym_names = false;
    } else if (arg == "--shared-dispatch") {
      options.shared_dispatch = true;
    } else if (arg == "--flat-dispatch") {
      options.flat_dispatch = true;
    } else if (arg == "--direct-static-sends") {
      options.direct_static_sends =
          true;  // (the default; kept so existing command lines still work)
    } else if (arg == "--no-direct-static-sends") {
      options.direct_static_sends = false;
    } else if (arg.compare(0, 17, "--recv-guards-in=") == 0 || arg.compare(0, 16, "--int-inline-in=") == 0) {
      const std::string file = arg.substr(arg.find('=') + 1);
      std::set<std::string> &into = arg[2] == 'r' ? options.recv_guards_in : options.int_inline_in;
      std::ifstream names(file);
      if (!names) {
        std::fprintf(stderr, "%s: cannot open\n", file.c_str());
        return 1;
      }
      for (std::string line; std::getline(names, line);) {
        // a comment is a whole line: a name has a '#' of its own
        if (line.empty() || line[0] == '#') continue;
        into.insert(line.substr(0, line.find("/b")));
      }
    } else if (arg == "--no-recv-guards") {
      options.recv_guards = false;
    } else if (arg == "--no-call-facts") {
      options.call_facts = false;
    } else if (arg == "--no-fast-entry") {
      options.fast_entry = false;
    } else if (arg == "--no-row-dispatch") {
      options.row_dispatch = false;
    } else if (arg == "--no-struct-flow") {
      options.struct_flow = false;
    } else if (arg == "--no-array-elems") {
      options.array_elems = false;
    } else if (arg == "--no-type-flow") {
      options.type_flow = false;
    } else if (arg == "--no-static-dynamic-sends") {
      options.static_dynamic_sends = false;
    } else if (arg == "--no-send-guard") {
      options.send_guard = false;
    } else if (arg == "--static-mixins") {
      options.static_mixins = true;  // (the default; kept so existing command lines still work)
    } else if (arg == "--no-static-mixins") {
      options.static_mixins = false;
    } else if (arg == "--world-enter") {
      options.world_enter = true;
    } else if (arg == "--trace-reflection") {
      options.trace_reflection = true;
    } else if (arg == "--no-flonum") {
      options.no_flonum = true;
    } else if (arg == "--no-flt-inline") {
      options.no_flt_inline = true;
    } else if (arg == "--no-isa-inline") {
      options.no_isa_inline = true;
    } else if (arg == "--no-iter-range-step") {
      options.no_iter_range_step = true;
    } else if (arg == "--no-iter-range-temp") {
      options.no_iter_range_temp = true;
    } else if (arg == "--no-top-direct") {
      options.no_top_direct = true;
    } else if (arg == "--no-case-guard") {
      options.no_case_guard = true;
    } else if (arg == "--no-core-first") {
      options.no_core_first = true;
    } else if (arg == "--no-core-natives") {
      options.no_core_natives = true;
    } else if (arg == "--no-const-narrow") {
      options.no_const_narrow = true;
    } else if (arg == "--no-core-consts") {
      options.no_core_consts = true;
    } else if (arg == "--no-enter-inline") {
      options.no_enter_inline = true;
    } else if (arg == "--no-send-ic-inline") {
      options.no_send_ic_inline = true;
    } else if (arg == "--no-attr-site") {
      options.no_attr_site = true;
    } else if (arg == "--no-attr-clear") {
      options.no_attr_clear = true;
    } else if (arg == "--no-attr-self-site") {
      options.no_attr_self_site = true;
    } else if (arg == "--no-fe-self-site") {
      options.no_fe_self_site = true;
    } else if (arg == "--no-fe-last-write") {
      options.no_fe_last_write = true;
    } else if (arg == "--refuse-core-redef") {
      options.refuse_core_redef = true;
    } else if (arg == "--no-num-short") {
      options.no_num_short = true;
    } else if (arg == "--no-flt-round") {
      options.no_flt_round = true;
    } else if (arg == "--no-flow-int-ops") {
      options.no_flow_int_ops = true;
    } else if (arg == "--no-flow-nil-arith") {
      options.no_flow_nil_arith = true;
    } else if (arg == "--no-flow-map-sites") {
      options.no_flow_map_sites = true;
    } else if (arg == "--no-flow-iter-params") {
      options.no_flow_iter_params = true;
    } else if (arg == "--check-core-results") {
      options.check_core_results = true;
    } else if (arg == "--no-flow-core-results") {
      options.no_flow_core_results = true;
    } else if (arg == "--no-unpack-kinds") {
      options.no_unpack_kinds = true;
    } else if (arg == "--no-unpack1-kinds") {
      options.no_unpack1_kinds = true;
    } else if (arg == "--no-int-iter-drop") {
      options.no_int_iter_drop = true;
    } else if (arg == "--no-array-new") {
      options.no_array_new = true;
    } else if (arg == "--no-init-free-blocks") {
      options.no_init_free_blocks = true;
    } else if (arg == "--no-def-rom") {
      options.no_def_rom = true;
    } else if (arg == "--no-um-plain") {
      options.no_um_plain = true;
    } else if (arg == "--attr-link-count") {
      options.attr_link_count = true;
    } else if (arg.rfind("--attr-link=", 0) == 0) {
      options.attr_link = arg.substr(12);
    } else if (arg == "--no-const-final") {
      options.no_const_final = true;
    } else if (arg == "--no-const-rom") {
      options.no_const_rom = true;
    } else if (arg == "--no-inline-calls") {
      options.no_inline_calls = true;
    } else if (arg == "--no-rt-direct") {
      options.no_rt_direct = true;
    } else if (arg == "--no-frame-reuse") {
      options.no_frame_reuse = true;
    } else if (arg == "--no-blk-rec-dyn") {
      options.no_blk_rec_dyn = true;
    } else if (arg == "--no-blk-rec-wide") {
      options.no_blk_rec_wide = true;
    } else if (arg == "--no-kw-rec") {
      options.no_kw_rec = true;
    } else if (arg == "--thread-state") {
      options.thread_state = true;
    } else if (arg == "--no-mul-inline") {
      options.no_mul_inline = true;
    } else if (arg == "--compact") {
      options.compact = 1;
    } else if (arg == "--no-compact") {
      options.compact = 0;
    } else if (arg == "--big-endian") {
      options.big_endian = true;
    } else if (arg == "--def-rows3") {
      options.def_rows3 = true;
    } else if (arg.rfind("--sym-map=", 0) == 0) {
      options.sym_map = arg.substr(10);
    } else if (arg == "--ivar-slot-hints") {
      options.ivar_slot_hints = true;  // (the default; kept so existing command lines still work)
    } else if (arg == "--no-ivar-slot-hints") {
      options.ivar_slot_hints = false;
    } else if (arg == "--no-ivar-direct") {
      options.no_ivar_direct = true;
    } else if (arg == "--no-accessor-slot-hints") {
      options.no_accessor_slot_hints = true;
    } else if (arg == "--source-positions") {
      options.source_positions = true;
    } else if (arg.rfind("--coverage-map=", 0) == 0) {
      options.coverage_map = arg.substr(15);
      options.no_inline_calls = true;
      options.fast_entry = false;
    } else if (arg == "--report-all") {
      report = true;
    } else if (arg == "--report-owners") {
      report = owners_only = true;
    } else if (arg == "--report-facts") {
      report_facts = true;
    } else if (arg.compare(0, 13, "--export-i64=") == 0) {
      options.i64_exports.push_back(arg.substr(13));
    } else if (arg.compare(0, 14, "--without-gem=") == 0) {
      options.without_gems.push_back(arg.substr(14));
    } else if (arg.compare(0, 7, "--gems=") == 0) {
      options.gems_set = true;
      std::string list = arg.substr(7);
      for (std::size_t at = 0; at <= list.size();) {
        const std::size_t comma = std::min(list.find(',', at), list.size());
        if (comma > at)
          options.gems.push_back(list.substr(at, comma - at));
        at = comma + 1;
      }
    } else if (arg == "--list-gems") {
      list_gems = true;
    } else if (arg == "--unused-gems") {
      unused_gems = true;
    } else if (arg == "--without-unused-gems") {
      without_unused = true;
    } else if (arg.compare(0, 13, "--dump-layer=") == 0) {
      dump_layer = arg.substr(13);
    } else if (arg == "--no-prune-uncalled") {
      no_prune = true;
    } else if (arg == "--prune-uncalled" || arg == "--prune-uncalled=strict") {
      options.prune_uncalled = true;
      options.prune_strict = arg != "--prune-uncalled";
    } else if (arg.compare(0, 16, "--world-methods=") == 0) {
      options.world_methods = arg.substr(16);
    } else if (arg.compare(0, 14, "--entry-point=") == 0) {
      options.entry_points.push_back(arg.substr(14));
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
        if (!line.empty())
          options.keep_names.push_back(line);
    } else if (arg.compare(0, 16, "--native-method=") == 0) {
      options.native_methods.push_back(arg.substr(16));
    } else if (arg.compare(0, 17, "--native-methods=") == 0) {
      // one name per line
      std::ifstream names(arg.substr(17));
      if (!names) {
        std::fprintf(stderr, "%s: cannot open\n", arg.substr(17).c_str());
        return 1;
      }
      for (std::string line; std::getline(names, line);)
        if (!line.empty())
          options.native_methods.push_back(line);
    } else if (arg.compare(0, 16, "--native-owners=") == 0) {
      // the class names the natives' sources mention, one per line
      std::ifstream names(arg.substr(16));
      if (!names) {
        std::fprintf(stderr, "%s: cannot open\n", arg.substr(16).c_str());
        return 1;
      }
      for (std::string line; std::getline(names, line);)
        if (!line.empty())
          options.native_owners.push_back(line);
    } else if (arg.compare(0, 15, "--native-names=") == 0) {
      // the method names and the ivars the natives' sources spell, one per line
      std::ifstream names(arg.substr(15));
      if (!names) {
        std::fprintf(stderr, "%s: cannot open\n", arg.substr(15).c_str());
        return 1;
      }
      for (std::string line; std::getline(names, line);)
        if (!line.empty()) options.native_names.insert(line);
      options.native_names_given = true;
    } else if (arg.compare(0, 18, "--type-flow-apart=") == 0) {
      options.type_flow_apart.push_back(arg.substr(18));
    } else if (arg.compare(0, 15, "--type-flow-in=") == 0) {
      options.type_flow_in.push_back(arg.substr(15));
    } else if (arg.compare(0, 17, "--module-natives=") == 0) {
      // tab-separated: module, method, symbol, arity
      std::ifstream rows(arg.substr(17));
      if (!rows) {
        std::fprintf(stderr, "%s: cannot open\n", arg.substr(17).c_str());
        return 1;
      }
      for (std::string line; std::getline(rows, line);) {
        if (line.empty() || line[0] == '#')
          continue;
        mrbbc::ModuleNative m;
        std::istringstream cols(line);
        if (!(cols >> m.owner >> m.method >> m.symbol >> m.arity)) {
          std::fprintf(stderr, "%s: a row needs module, method, symbol and arity: %s\n", arg.substr(17).c_str(), line.c_str());
          return 1;
        }
        options.module_natives.push_back(std::move(m));
      }
    } else if (arg.compare(0, 16, "--typed-natives=") == 0) {
      std::string error;
      if (!read_typed_natives(arg.substr(16), options.typed_natives, error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
      }
    } else if (arg.compare(0, 18, "--untyped-natives=") == 0) {
      std::string error;
      if (!read_untyped_natives(arg.substr(18), options.untyped_natives,
                                error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
      }
    } else if (arg.compare(0, 9, "--module=") == 0) {
      // METHOD_BASE,BLOCK_BASE: an open-world module (mrb_lower.hpp,
      // LowerOptions::module_mode)
      int mb = -1, bb = -1;
      char tail = 0;
      if (std::sscanf(arg.c_str() + 9, "%d,%d%c", &mb, &bb, &tail) != 2 ||
          mb < 0 || bb < 0 || mb >= (1 << 20)) {
        usage = true;
      } else {
        options.module_mode = true;
        options.method_base = mb;
        options.block_base = bb;
      }
    } else if (path == nullptr && arg.compare(0, 2, "--") != 0) {
      path = argv[i];
    } else {
      usage = true;
    }
  }
  if (list_gems && !usage && !(without_unused && path != nullptr)) {
    // the gems of the build the options describe, one per line, a removed one
    // with a leading "-"
    try {
      for (const std::string& g :
           mrbbc::GemLayers(options.gems, options.gems_set,
                            options.without_gems)
               .listing())
        std::printf("%s\n", g.c_str());
    } catch (const std::exception& e) {
      std::fprintf(stderr, "%s\n", e.what());
      return 2;
    }
    return 0;
  }
  if (!dump_layer.empty() && !usage)
    return dump_gem_layer(dump_layer);
  if (usage || path == nullptr) {
    std::fprintf(stderr, "usage: %s [--value=8|4|16] [--pointer=8|4] [--no-ic] [--literal-respond-to] [--no-private-names] [--no-static-const] [--static-const-only=FILE] [--static-const-list=FILE] [--static-const-report] [--call-error-bytes=N] [--no-live-roots] [--no-frame-dead] [--no-slow-rare] [--no-accessor-cell] [--no-jump-thread] [--no-kw-rebuild-elide] [--no-cmp-direct] [--no-ver-loops] [--no-vec-loops] [--no-ver-regions] [--no-ver-kernel] [--no-ver-hoist] [--shared-dispatch] [--flat-dispatch] [--no-direct-static-sends] [--no-closed-consts] [--no-recv-guards] [--no-static-mixins] [--recv-guards-in=FILE] [--int-inline-in=FILE] [--no-flt-inline] [--no-flonum] [--no-enter-inline] [--no-send-ic-inline] [--no-attr-site] [--no-attr-clear] [--no-num-short] [--no-flt-round] [--no-flow-core-results] [--check-core-results] [--no-flow-map-sites] [--no-flow-iter-params] [--no-flow-int-ops] [--no-flow-nil-arith] [--no-unpack-kinds] [--no-unpack1-kinds] [--no-int-iter-drop] [--no-array-new] [--no-init-free-blocks] [--no-iter-range-temp] [--refuse-core-redef] [--no-attr-self-site] [--no-fe-self-site] [--no-fe-last-write] [--no-inline-calls] [--no-def-rom] [--no-const-rom] [--no-const-final] [--no-um-plain] [--no-send-guard] [--attr-link=FILE] [--attr-link-count] [--no-rt-direct] [--no-frame-reuse] [--no-blk-rec-dyn] [--no-blk-rec-wide] [--no-kw-rec] [--thread-state] [--no-mul-inline] [--compact|--no-compact] [--big-endian] [--ivar-slot-hints] [--no-ivar-direct] [--no-isa-inline] [--no-iter-range-step] [--no-core-consts] [--no-const-narrow] [--no-core-first] [--no-case-guard] [--no-top-direct] [--no-accessor-slot-hints] [--def-rows3] [--sym-ids|--strip-symtab|--sym-names|--no-sym-names|--no-symtab] [--world-enter] [--export-i64=NAME ...] [--native-method=NAME ...] [--native-methods=FILE] [--module-natives=FILE] [--native-owners=FILE] [--native-names=FILE] [--no-type-flow] [--no-array-elems] [--no-struct-flow] [--no-row-dispatch] [--type-flow-in=SCOPE ...] [--type-flow-apart=SCOPE ...] [--typed-natives=FILE] [--untyped-natives=FILE] [--module=METHOD_BASE,BLOCK_BASE] [--prune-uncalled[=strict]|--no-prune-uncalled] [--entry-point=OWNER#METHOD[/ARGC] ...] [--keep-name=NAME ...] [--keep-names=FILE] [--gems=GEM,...] [--without-gem=GEM ...] [--without-unused-gems] [--trace-reflection] [--report-all|--report-owners] [--world-methods=FILE] program.rite\n"
                 "       %s [--gems=GEM,...] [--without-gem=GEM ...] --list-gems\n"
                 "       %s [--gems=GEM,...] [--without-gem=GEM ...] (--unused-gems | --without-unused-gems --list-gems) program.rite\n"
                 "       %s --dump-layer=core|GEM\n", argv[0], argv[0], argv[0], argv[0]);
    return 2;
  }
  // Entry points name the program's roots, so the bodies nothing can call from them are pruned unless --no-prune-uncalled.
  if (no_prune) options.prune_uncalled = false;
  else if (!options.entry_points.empty()) options.prune_uncalled = true;
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "%s: cannot open\n", path);
    return 1;
  }
  std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                  std::istreambuf_iterator<char>());
  try {
    mrb::Module m = mrb::read_module(bytes.data(), bytes.size());
    mrbbc::repair_super_blocks(m);
    mrbbc::kernel_calls_as_self_calls(m);
    mrbbc::scope_object_singleton_constants(m);
    if (unused_gems || without_unused) {
      std::string why;
      const std::vector<std::string> out = mrbbc::unused_gems(m, options, &why);
      if (!why.empty())
        std::fprintf(stderr, "mrbbc_lower: every gem kept: %s\n", why.c_str());
      if (unused_gems) {
        for (const std::string& g : out)
          std::printf("%s\n", g.c_str());
        return 0;
      }
      options.without_gems.insert(options.without_gems.end(), out.begin(),
                                  out.end());
      if (list_gems) {
        for (const std::string& g :
             mrbbc::GemLayers(options.gems, options.gems_set,
                              options.without_gems)
                 .listing())
          std::printf("%s\n", g.c_str());
        return 0;
      }
    }
    if (report_facts) {
      for (const std::string& line : mrbbc::report_facts(m, options))
        std::printf("%s\n", line.c_str());
      return 0;
    }
    if (report) {
      std::size_t functions = 0;
      std::vector<std::string> owners;
      const std::vector<std::string> lines =
          mrbbc::report_refusals(m, options, &functions, &owners);
      if (owners_only) {
        for (const std::string& line : owners)
          std::printf("%s\n", line.c_str());
        return 0;
      }
      std::set<std::string> refused;
      for (const std::string& line : lines) {
        std::printf("%s\n", line.c_str());
        refused.insert(line.substr(0, line.find_first_of(" :")));
      }
      std::fprintf(stderr, "report: %zu refusals in %zu of %zu functions\n",
                   lines.size(), refused.size(), functions);
      return lines.empty() ? 0 : 3;
    }
    std::string ir = mrbbc::lower_module(m, path, options);
    const std::size_t ir_size =
        ir.size();  // before data(): its exclusive loan of ir conflicts with a
                    // later size()
    std::fwrite(ir.data(), 1, ir_size, stdout);
  } catch (const mrbbc::Refused& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 3;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
  }
  return 0;
}
