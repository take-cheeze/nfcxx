#!/usr/bin/env bash
# Path B stage 1: build a cpfe whose back end is ours (be/nfcxx_be.c) instead of EDG's C generator.
#
# 3rd/edg stays untouched. build/pathb/tree is a patched *view* of it: every entry is a symlink into the
# submodule except the few things we change:
#   src/CMakeLists.txt             c_gen_be.c -> nfcxx_be.c in CORE_FRONT_END_SOURCE_FILES
#   src/nfcxx_be.{c,h}, nfcxx_names.h   copies of be/ (the new back end and its name tables)
##   cmake/macro-conf/nfcxx-pathb/  macro config: BACK_END_IS_C_GEN_BE=0, DO_IL_LOWERING=1, everything else as
#                                  linux-gcc-release (so the IL is lowered exactly as the C generator sees it)
# Result: build/pathb/cmake/bin/cpfe. scripts/pathb-dump.rb runs it from build/pathb/edg-base like the driver does.
# Reruns refresh the tree and rebuild only what changed (build/pathb/cmake is kept).
#   PATHB_EMSCRIPTEN=1   build the same cpfe for the browser with Emscripten (emcc on PATH: scripts/setup-emsdk.sh) into
#                        build/pathb-wasm: cmake/bin/cpfe.js and cpfe.wasm, a module (createCpfe) whose callMain runs one
#                        compilation, with Emscripten's in-memory file system (docs/notes/pathb-wasm-frontend.md)
set -euo pipefail
# SoftFloat's pinned commit, cloned anonymously. Retried, and git is told never to prompt: a runner whose first anonymous
# clone fails would otherwise sit at "Username for https://github.com", which cannot be answered in CI.
clone_softfloat() {
  local attempt
  for attempt in 1 2 3; do
    rm -rf "$sf"
    if GIT_TERMINAL_PROMPT=0 git clone -q https://github.com/ucb-bar/berkeley-softfloat-3.git "$sf" &&
       git -C "$sf" checkout -q "$sf_commit"; then
      return 0
    fi
    echo "setup-pathb: the SoftFloat clone failed (attempt $attempt of 3)" >&2
    sleep $((attempt * 15))
  done
  echo "setup-pathb: could not clone SoftFloat at $sf_commit" >&2
  return 1
}
root=$(cd "$(dirname "$0")/.." && pwd)
src=${PATHB_EDG_SRC:-$root/3rd/edg}   # PATHB_EDG_SRC: an EDG checkout elsewhere (worktrees with an empty 3rd/)
emscripten=${PATHB_EMSCRIPTEN:-0}
if [ "$emscripten" = 1 ]; then out=${PATHB_OUT:-$root/build/pathb-wasm}; else out=${PATHB_OUT:-$root/build/pathb}; fi
# PATHB_OUT: build somewhere else (scratch builds, other checkouts)
tree=$out/tree

if [ ! -f "$src/CMakeLists.txt" ]; then
  git -C "$root" submodule update --init --depth 1 3rd/edg
fi

rm -rf "$tree"; mkdir -p "$tree/src" "$tree/cmake/macro-conf/nfcxx-pathb"  # keep $out/cmake: incremental rebuilds

# Symlink the submodule's top level, src/ and cmake/macro-conf/, so only what we patch is a real file.
link_all() { # link_all <from-dir> <to-dir> <exclude-name>...
  local from=$1 to=$2; shift 2
  for e in "$from"/* "$from"/.[!.]*; do
    [ -e "$e" ] || continue
    local n; n=$(basename "$e")
    for x in "$@"; do [ "$n" = "$x" ] && continue 2; done
    ln -s "$e" "$to/$n"
  done
}
link_all "$src" "$tree" src cmake
link_all "$src/src" "$tree/src" CMakeLists.txt attribute.c decls.c preproc.c pragma.c scope_stk.c statements.c
link_all "$src/cmake" "$tree/cmake" macro-conf
link_all "$src/cmake/macro-conf" "$tree/cmake/macro-conf" nfcxx-pathb
# EDG's top CMakeLists.txt builds a Release on macOS as a universal binary (CMAKE_OSX_ARCHITECTURES arm64;x86_64). The
# harness is for the host only: its SoftFloat archive is the host's, so a second architecture cannot link. Drop that line.
rm -f "$tree/CMakeLists.txt"
sed '/set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64")/d' "$src/CMakeLists.txt" > "$tree/CMakeLists.txt"
! grep -q 'CMAKE_OSX_ARCHITECTURES "arm64;x86_64"' "$tree/CMakeLists.txt" || { echo "setup-pathb: universal-binary patch failed" >&2; exit 1; }

# 1. Back end swap: c_gen_be.c is no longer compiled; nfcxx_be.c takes its place in the CORE list.
sed 's/attribute\.c c_gen_be\.c cfe\.c/attribute.c nfcxx_be.c nfcxx_ir.c cfe.c/' "$src/src/CMakeLists.txt" > "$tree/src/CMakeLists.txt"
grep -q 'attribute.c nfcxx_be.c nfcxx_ir.c cfe.c' "$tree/src/CMakeLists.txt" || { echo "setup-pathb: CORE list patch failed" >&2; exit 1; }
cp "$root"/be/nfcxx_be.c "$root"/be/nfcxx_be.h "$root"/be/nfcxx_be_int.h "$root"/be/nfcxx_ir.c "$root"/be/nfcxx_ir_eh.h "$root"/be/nfcxx_vec_rt.h "$root"/be/nfcxx_names.h "$tree/src/"

# 1b. SYCL kernel attributes: [[sycl::reqd_sub_group_size(N)]] is a known attribute (namespace sycl, one integral
# constant argument, evaluated in the template instance), so the back end can read N (be/nfcxx_ir.c: ir_kernel_attrs).
# ggml-sycl's flash-attention tile kernels need 32-lane sub-groups; without the entry EDG drops the attribute.
# Likewise gcc's __attribute__((uninitialized)), the opt-out of -ftrivial-auto-var-init (be/nfcxx_ir.c: ir_decl_zero).
rm -f "$tree/src/attribute.c"   # a symlink into the EDG checkout: the patched table must be a file of its own
sed -e 's/^  "_Clang",$/  "_Clang",\n  "sycl",/' \
    -e 's/^  { "carries_dependency", "", "c+", ak_carries_dependency },$/&\n  { "reqd_sub_group_size", "(ci)", "c+[sycl]", ak_unrecognized },/' \
    -e 's/^  { "unused", "", "gx", ak_unused },$/&\n  { "uninitialized", "", "gx", ak_unrecognized },\n  { "annotate", "(sn)", "gx", ak_unrecognized },/' \
  "$src/src/attribute.c" > "$tree/src/attribute.c"
grep -q '"reqd_sub_group_size", "(ci)"' "$tree/src/attribute.c" && grep -q '"uninitialized", ""' "$tree/src/attribute.c" && grep -q '"annotate", "(sn)"' "$tree/src/attribute.c" && grep -q '^  "sycl",$' "$tree/src/attribute.c" ||
  { echo "setup-pathb: attribute table patch failed" >&2; exit 1; }

# 1c. `#pragma omp` lines (be/nfcxx_omp_fe.h): with NFCXX_IR_OPENMP=1 they are in the IL, macro-expanded, bound to a statement
# (INCLUDE_UNRECOGNIZED_PRAGMAS_IN_IL below), for be/nfcxx_omp.h; any other unknown pragma is dropped with EDG's warning.
cp "$root/be/nfcxx_omp_fe.h" "$root/be/nfcxx_omp.h" "$root/be/nfcxx_nested.h" "$root/be/nfcxx_nested_ir.h" \
   "$root/be/nfcxx_cint.h" "$root/be/nfcxx_cint_lower.h" "$root/be/nfcxx_complex_lower.h" "$root/be/nfcxx_pretty.h" \
   "$root/be/nfcxx_fetched_token.h" "$root/be/nfcxx_region_file.h" "$tree/src/"
ruby - "$src/src" "$tree/src" <<'RB'
from, to = ARGV
# patched: the file has edits already, and these go on top of them
edit = lambda do |file, edits, patched: false|
  text = File.binread("#{patched ? to : from}/#{file}")
  edits.each do |old, new, count|
    n = text.scan(old).size
    abort "setup-pathb: patch of #{file}: #{n} matches, expected #{count}, of #{old.inspect}" unless n == count
    text = text.gsub(old) { new.respond_to?(:call) ? new.call($~) : new }
  end
  File.unlink("#{to}/#{file}") if File.symlink?("#{to}/#{file}") # an older tree links to EDG's own file
  File.binwrite("#{to}/#{file}", text)
end
inc = %(#include "nfcxx_omp_fe.h"\n)
edit.call("preproc.c", [
  [%(#include "literals.h"\n), %(#include "literals.h"\n#{inc}), 1],
  ["      pkdp = pragma_description_for_pragma_kind[(int)pk_unrecognized];\n",
   "      if (nfcxx_openmp_on() && curr_token == tok_identifier && len_of_curr_token == 3 &&\n" \
   "          strncmp(start_of_curr_token, \"omp\", 3) == 0) {\n" \
   "        pkdp = pragma_description_for_pragma_kind[(int)pk_unrecognized];\n" \
   "        (void)nfcxx_omp_note(pos_curr_token.seq, pos_curr_token.column, start_of_curr_token);\n" \
   "      }\n", 1],
  # the note has the text with its macros expanded, as the pragma does
  [/(?<=pp_dir_string_buffer\);\n)(?=#if DEBUG\n      if \(db_flag_is_set\("pragma_string"\)\) \{\n        fprintf\(f_debug, "pp-token pragma string)/,
   "      if (nfcxx_openmp_on() && pkdp->kind == (a_pragma_kind)pk_unrecognized)\n" \
   "        nfcxx_omp_spaced(ppp->pragma_text);\n        nfcxx_omp_retext(id_pos->seq, id_pos->column, ppp->pragma_text);\n", 1]])
# `[[omp::directive(...)]]` is a pragma on the token after it, and `__has_attribute` knows it
edit.call("lexical.c", [
  [%(#include "ms_metadata.h"\n), %(#include "ms_metadata.h"\n#define NFCXX_OMP_LEXER 1\n#{inc}), 1],
  # (before a template's tokens are recorded: they have the pragma, not the attribute)
  ["  curr_token = ctoken;\n  if (curr_lexical_state_stack_entry->cache_tokens &&\n",
   "  curr_token = ctoken;\n" \
   "  if (curr_token == tok_lbracket && !gotten_from_cache && nfcxx_openmp_on() && !C_mode() && !nfcxx_omp_attributes_busy && !fetch_pp_tokens &&\n" \
   "      !in_preprocessing_directive && !fetching_tokens_from_insert_string()) {\n" \
   "    a_boolean suspended = curr_lexical_state_stack_entry->suspend_caching_tokens;\n" \
   "    curr_lexical_state_stack_entry->suspend_caching_tokens = TRUE;\n" \
   "    (void)nfcxx_omp_attributes();\n" \
   "    curr_lexical_state_stack_entry->suspend_caching_tokens = suspended;\n  }\n" \
   "  if (curr_lexical_state_stack_entry->cache_tokens &&\n", 1]], patched: false)
edit.call("attribute.c", [
  # a lambda's body is constexpr only when it can be, as gcc has it
  ["             vp->source_corresp.enclosing_routine->is_constexpr) {\n    /* Give a discretionary error on use within a constexpr routine as this\n",
   "             vp->source_corresp.enclosing_routine->is_constexpr &&\n             vp->source_corresp.enclosing_routine->is_lambda_body) {\n" \
   "    vp->source_corresp.enclosing_routine->is_constexpr = FALSE;\n" \
   "  } else if (vp->source_corresp.enclosing_routine != NULL &&\n             vp->source_corresp.enclosing_routine->is_constexpr) {\n    /* Give a discretionary error on use within a constexpr routine as this\n", 1],
  ["    vp->cleanup_routine = sym->variant.routine.ptr;\n", "    vp->cleanup_routine = sym->variant.routine.ptr;\n    { extern int nfcxx_cleanup_seen; nfcxx_cleanup_seen = 1; }\n", 1]], patched: true)
edit.call("macro.c", [
  # a raw string literal with a suffix (R"(..)"sv) is a tok_ud_literal: its line ends stayed the two characters `\\n` in a macro argument
  ["      curr_token == tok_string_literal && raw_string_literals_enabled &&\n",
   "      (curr_token == tok_string_literal ||\n" \
   "       (curr_token == tok_ud_literal && scan_encoding_prefix(start_of_curr_token) != SCLK_NOT_A_LITERAL)) && raw_string_literals_enabled &&\n", 2],
  ["                  curr_token == tok_string_literal &&\n                  raw_string_literals_enabled &&\n",
   "                  (curr_token == tok_string_literal || curr_token == tok_ud_literal) &&\n                  raw_string_literals_enabled &&\n", 1],
  # gcc has __has_cpp_attribute in C too
  ["  if (C_dialect == C_dialect_cplusplus &&\n      define_portable_feature_test_macros) {\n    has_cpp_attribute_symbol",
   "  if ((C_dialect == C_dialect_cplusplus || gcc_mode) &&\n      define_portable_feature_test_macros) {\n    has_cpp_attribute_symbol", 1],
  # The names cxx_* of __has_feature and __has_extension are C++'s: in C gcc knows cxx_binary_literals only (the table's flags are for
  # both languages: upb takes cxx_alignof for the keyword alignof). gcc also knows `tls`.
  ["        if (feature != NULL) {\n          feature_supported = (feature->enabled != NULL && *feature->enabled);\n",
   "        if (gcc_mode || gpp_mode) {\n" \
   "          if (C_mode() && strncmp(feature_name, \"cxx_\", 4) == 0 && strcmp(feature_name, \"cxx_binary_literals\") != 0) feature = NULL, feature_name = NULL;\n" \
   "          else if (strcmp(feature_name, \"tls\") == 0) feature = NULL, feature_name = NULL, feature_supported = TRUE;\n" \
   "        }\n" \
   "        if (feature_name == NULL) {\n        } else if (feature != NULL) {\n          feature_supported = (feature->enabled != NULL && *feature->enabled);\n", 1],
  # C has no token `::`: the text has two `:` with a separator between
  ["    p = macro_arg->expanded_text;\n    end_of_arg = p + macro_arg->expanded_len;\n",
   "    p = macro_arg->expanded_text;\n    end_of_arg = p + macro_arg->expanded_len;\n" \
   "    STATIC_THREAD char nfcxx_arg[256];\n" \
   "    if (ns_id_ptr != NULL && C_mode() && macro_arg->expanded_len < sizeof nfcxx_arg) {\n" \
   "      char *to = nfcxx_arg;\n      for (; p != end_of_arg; ++p) {\n" \
   "        if (p[0] == LE_ESCAPE && p + 1 != end_of_arg && p[1] == LE_END_OF_TOKEN) { ++p; continue; }\n        *to++ = *p;\n      }\n" \
   "      p = nfcxx_arg;\n      end_of_arg = to;\n    }\n", 1],
  [%(#include "lower_eh.h"\n), %(#include "lower_eh.h"\n#{inc}), 1],
  ["      a_const_char *attribute_name = clang_feature_test_id(map, NULL,\n" \
   "                                                           &arg_position);\n      if (attribute_name != NULL &&\n",
   "      a_const_char *nfcxx_ns = NULL;\n      a_const_char *attribute_name = clang_feature_test_id(map, gnu_mode ? &nfcxx_ns : NULL,\n" \
   "                                                           &arg_position);\n" \
   "      if (nfcxx_ns == NULL && attribute_name != NULL && gnu_mode) attribute_name = clang_feature_test_id(map, NULL, &arg_position);\n" \
   "      if (attribute_name != NULL && nfcxx_ns != NULL) {\n" \
   "        size_t nfcxx_n;\n        char nfcxx_bare[128];\n" \
   "        a_boolean nfcxx_gnu = (strncmp(nfcxx_ns, \"gnu\", 3) == 0 && strchr(\"_abcdefghijklmnopqrstuvwxyz0123456789\", nfcxx_ns[3]) == NULL || (strncmp(nfcxx_ns, \"gnu\", 3) == 0 && nfcxx_ns[3] == LE_ESCAPE)) || strncmp(nfcxx_ns, \"__gnu__\", 7) == 0;\n" \
   "        nfcxx_n = (size_t)strspn(attribute_name, \"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_\");\n" \
   "        if (nfcxx_n >= sizeof nfcxx_bare) nfcxx_n = sizeof nfcxx_bare - 1;\n" \
   "        if (nfcxx_n > 4 && strncmp(attribute_name, \"__\", 2) == 0 && strncmp(attribute_name + nfcxx_n - 2, \"__\", 2) == 0) { attribute_name += 2; nfcxx_n -= 4; }\n" \
   "        memcpy(nfcxx_bare, attribute_name, nfcxx_n);\n        nfcxx_bare[nfcxx_n] = '\\0';\n" \
   "        strcpy(repl_text, nfcxx_omp_has_attribute(nfcxx_ns, nfcxx_bare, C_mode()) || (nfcxx_gnu && attribute_is_supported(nfcxx_bare, NULL, af_gnu)) ? \"1\" : \"0\");\n" \
   "      } else if (attribute_name != NULL &&\n", 1],
  ["      if (attribute_name != NULL &&\n          attribute_is_supported(attribute_name, namespace_name,\n",
   "      if (attribute_name != NULL && nfcxx_omp_has_attribute(namespace_name, attribute_name, C_mode())) {\n        value = \"1\";\n" \
   "      } else if (attribute_name != NULL &&\n          attribute_is_supported(attribute_name, namespace_name,\n", 1]], patched: false)
# GNU C and C++: `__extension__` more than once, arithmetic on void pointers in C++, `int += pointer` in C, and the parameters of C that are
# declared before the list (`int f(int n; int a[n], int n)`). A bound that needs one of those is dropped where it means nothing (the first
# of the parameter), and is an unknown name elsewhere.
edit.call("expr.c", [
  ["          if (gcc_mode && (is_void_type(type_pointed_to(operand->type)) ||\n",
   "          if ((gcc_mode || gpp_version_is(>=40400)) && (is_void_type(type_pointed_to(operand->type)) ||\n", 1],
  ["          if (gcc_mode && (is_void_type(type_pointed_to(operand.type)) ||\n",
   "          if ((gcc_mode || gpp_version_is(>=40400)) && (is_void_type(type_pointed_to(operand.type)) ||\n", 1],
  ["  if (curr_token == tok_extension) {\n    /* Ignore the GNU __extension__ annotation. */\n    (void)get_token();\n",
   "  if (curr_token == tok_extension) {\n    /* Ignore the GNU __extension__ annotation. */\n    while (get_token() == tok_extension) ;\n", 1],
  ["        case tok_plus_assign:\n          if (!C_mode() &&\n",
   "        case tok_plus_assign:\n          if (C_mode() && gcc_mode && is_integral_type(operand_1->type) && is_pointer_type(operand_2.type) &&\n" \
   "              !is_vla_type(type_pointed_to(operand_2.type))) {\n" \
   "            if (!is_bool_type(operand_1->type))\n" \
   "              expr_pos_ty2_diagnostic(es_warning, ec_incompatible_assignment_operands, &operand_2.position, operand_2.type, operand_1->type);\n" \
   "            if (is_void_type(type_pointed_to(operand_2.type)) || is_function_type(type_pointed_to(operand_2.type)) ||\n" \
   "                check_object_pointer_operand(&operand_2, type_not_arithmetic_or_pointer_code())) pointer_add_sub = TRUE;\n" \
   "            break;\n          }  /* if */\n" \
   "          if (!C_mode() &&\n", 1],
  ["          if (is_bool_type(operation_type)) operation_type = operand_2.type;\n",
   "          if (!is_pointer_type(operation_type)) operation_type = operand_2.type;\n", 1]], patched: false)
edit.call("declarator.c", [
  ["      lparen_pos = pos_curr_token;\n      /* Advance past the left parenthesis. */\n",
   "      lparen_pos = pos_curr_token;\n      nfcxx_omp_declarator();\n      /* Advance past the left parenthesis. */\n", 1],
  ["  an_attribute_ptr  attributes = scan_attributes(al_declarator_id);\n",
   "  nfcxx_omp_declarator();\n  an_attribute_ptr  attributes = scan_attributes(al_declarator_id);\n", 1],
  # (a name that was looked past has them already)
  [/(?<=^    curr_construct_end_position = end_pos_curr_token;\n#endif \/\* EXTRA_SOURCE_POSITIONS_IN_IL \*\/\n)(?=    \(void\)get_token\(\);\n  \} else \{\n    if \(!\(input_flags & DI_IS_FRIEND_DECL\)\))/, "    nfcxx_omp_declarator();\n", 1],
  [%(#include "ms_attrib.h"\n), %(#include "ms_attrib.h"\n\nBEGIN_EDG_NAMESPACE\nvoid nfcxx_omp_declarator(void);\nEND_EDG_NAMESPACE\n), 1],
  ["        } else {\n          done = !loop_token(tok_comma);\n        }  /* if */\n        remove_stop_token(tok_comma);\n        /* If this was actually a pack",
   "        } else {\n          done = !loop_token(tok_comma);\n        }  /* if */\n        remove_stop_token(tok_comma);\n" \
   "        if (done && curr_token == tok_semicolon && C_mode() && gnu_mode) {\n" \
   "          nfcxx_forward_params(func_info->param_id_list);\n" \
   "          pop_scope();\n" \
   "          (void)push_scope((a_scope_kind)sck_func_prototype, NO_SCOPE_NUMBER, *new_type_ptr, (a_routine_ptr)NULL);\n" \
   "          scope_stack_top().decl_parse_state = state;\n" \
   "          func_info->scope_number = scope_stack[depth_scope_stack].number;\n" \
   "          func_info->param_id_list = NULL;\n          extra_info->param_type_list = NULL;\n" \
   "          last_param_id = NULL;\n          last_param_type = NULL;\n          param_number = 0;\n" \
   "          any_variadic_params = begin_potential_pack_expansion_context(&pesep);\n          done = FALSE;\n          continue;\n        }\n" \
   "        /* If this was actually a pack", 1],
  ["static a_boolean is_prototyped_parameter_list_start(void)\n",
   "/* The current token is the `;` after parameters that GNU C lets a list declare in advance. They are declared again in the list: only the\n" \
   "   bounds of arrays can need them before. */\n" \
   "static void nfcxx_forward_params(a_param_id_ptr ids)\n{\n" \
   "  a_token_cache rest, kept;\n  a_param_id_ptr p;\n  int depth = 0;\n  size_t i, n, k;\n" \
   "  (void)get_token();\n" \
   "  while (curr_token != tok_end_of_source && !(depth == 0 && (curr_token == tok_rparen || curr_token == tok_semicolon))) {\n" \
   "    if (curr_token == tok_lparen || curr_token == tok_lbracket || curr_token == tok_lbrace) depth++;\n" \
   "    else if (curr_token == tok_rparen || curr_token == tok_rbracket || curr_token == tok_rbrace) depth--;\n" \
   "    cache_curr_token(&rest);\n    (void)get_token();\n  }\n" \
   "  n = rest.length();\n" \
   "  for (i = 0, depth = 0; i < n; i++) {\n" \
   "    a_token_kind t = rest[i]->get_kind();\n    a_boolean uses = FALSE;\n" \
   "    if (t == tok_lbracket && depth == 0 && i > 0 && rest[i - 1]->is_identifier()) {\n" \
   "      int d = 0;\n" \
   "      for (k = i; k < n; k++) {\n" \
   "        a_token_kind u = rest[k]->get_kind();\n" \
   "        if (u == tok_lbracket || u == tok_lparen) d++;\n" \
   "        else if ((u == tok_rbracket || u == tok_rparen) && --d == 0) break;\n" \
   "        if (rest[k]->is_identifier())\n" \
   "          for (p = ids; p != NULL; p = p->next) if (p->symbol != NULL && rest[k]->get_symbol_locator()->symbol_header == p->symbol->header) uses = TRUE;\n" \
   "      }\n" \
   "      if (uses && k < n) { kept.append_token(rest[i]); kept.append_token(rest[k]); i = k; continue; }\n" \
   "    }\n" \
   "    if (t == tok_lparen) depth++; else if (t == tok_rparen) depth--;\n" \
   "    kept.append_token(rest[i]);\n  }\n" \
   "  rescan_cached_tokens(&kept);\n}\n\n" \
   "static a_boolean is_prototyped_parameter_list_start(void)\n", 1]], patched: false)
edit.call("pragma.c", [
  [%(#include "layout.h"\n), %(#include "layout.h"\n#define NFCXX_OMP_PRAGMAS 1\n#{inc}), 1],
  # `declare reduction` becomes functions, declared where it stands
  ["      if (binding_kind == pbk_next_construct) {\n        /* Add the entry to the end of the list of pragmas for the current\n",
   "      if (binding_kind == pbk_next_construct && nfcxx_omp_declares(spp.ptr())) {\n        continue;\n" \
   "      } else if (binding_kind == pbk_next_construct) {\n        /* Add the entry to the end of the list of pragmas for the current\n", 1],
  # the text of the line has its macros expanded
  [/(?<=\/\*expand_macros=\*\/)FALSE(?=,[^\n]*Do not change\. \*\/$)/, "TRUE", 1],
  ["    ppp->il_pragma_entry = pp;\n",
   "    ppp->il_pragma_entry = pp;\n" \
   "    if (nfcxx_openmp_on() && entity_kind == iek_routine) nfcxx_omp_varies((void *)entity_ptr, ppp->id_position.seq, ppp->pragma_text);\n" \
   "    if (nfcxx_openmp_on() && ppp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized) {\n" \
   "      nfcxx_omp_text *line = nfcxx_omp_note(ppp->id_position.seq, ppp->id_position.column, ppp->pragma_text);\n" \
   "      if (entity_kind != iek_statement && nfcxx_omp_has_statement(ppp->pragma_text)) line->passed = 1; else line->bound = 1;\n" \
   "    }\n", 1],
  # reading past the line is no error yet: it may be a look-ahead
  ["      case pbk_next_construct:\n        if (pkdp->error_severity != es_none) {\n",
   "      case pbk_next_construct:\n" \
   "        if (nfcxx_openmp_on() && pkdp->kind == (a_pragma_kind)pk_unrecognized) {\n" \
   "          nfcxx_omp_note(spp->id_position.seq, spp->id_position.column, spp->pragma_text)->passed = 1;\n" \
   "        } else if (pkdp->error_severity != es_none) {\n", 1]])
# a variable that only a directive names is used
edit.call("scope_stk.c", [
  [%(#include "exprutil.h"\n), %(#include "exprutil.h"\n#{inc}), 1],
  [/(?<=^\*\/\n\{\n)(?=  if \(normal_severity == es_none\) \{\n    \/\* Call the diagnostic routine anyway)/,
   "  if (nfcxx_openmp_on() && sym->header->identifier != NULL &&\n" \
   "      nfcxx_omp_names(sym->header->identifier, sym->header->identifier_length)) return;\n", 1]])
edit.call("statements.c", [
  [%(#include "func_def.h"\n), %(#include "func_def.h"\n#define NFCXX_OMP_STATEMENTS 1\n#{inc}), 1],
  ["cannot_bind_to_curr_construct();", "nfcxx_omp_bind_stand_alone(TRUE);", 6],
  ["prefix_attributes = scan_attributes(al_prefix);", "prefix_attributes = nfcxx_omp_statement_attributes();", 2],
  [/^        \(void\)select_curr_construct_pragmas\(\/\*add_to_list=\*\/FALSE\);\n(?=        if \(struct_stmt_stack_top)/,
   "        (void)select_curr_construct_pragmas(/*add_to_list=*/FALSE);\n        nfcxx_omp_bind_stand_alone(FALSE);\n", 1],
  # the expressions of a statement's directives are scanned before it
  ["  struct_stmt_stack_top().fallthrough_statement = NULL;\n  switch(curr_token) {\n",
   "  nfcxx_omp_guard nfcxx_omp_around;\n  nfcxx_omp_prepare();\n  struct_stmt_stack_top().fallthrough_statement = NULL;\n  switch(curr_token) {\n", 1]])
# the templates that make, copy and destroy objects of a class. nfcxx_omp_at_end: lines with no declaration after them
edit.call("decls.c", [
  [%(#include "ms_attrib.h"\n), %(#include "ms_attrib.h"\n#define NFCXX_OMP_LISTS 1\n#{inc}), 1],
  ["  while ((curr_token != tok_end_of_source &&\n          (is_top_level || curr_token != tok_rbrace)) ||\n",
   "  while (nfcxx_omp_at_end(), (curr_token != tok_end_of_source &&\n          (is_top_level || curr_token != tok_rbrace)) ||\n", 1],
  ["  if (curr_token == tok_end_of_source) {\n    /* Empty translation unit -- okay in C++ mode. */\n",
   "  nfcxx_omp_at_end();\n  if (curr_token == tok_end_of_source) {\n    /* Empty translation unit -- okay in C++ mode. */\n", 1],
  ["  if (!dps->marked_as_gnu_extension && curr_token == tok_extension) {\n", "  while (curr_token == tok_extension) {\n", 1],
  ["  } else {\n    scan_namespace_declaration_list(/*is_top_level=*/TRUE);\n",
   "  } else {\n    if (nfcxx_openmp_on() && !C_mode())\n" \
   "      insert_string_into_token_stream(nfcxx_omp_prelude(cpp11_mode), /*insert_after=*/FALSE, /*p_expand_macros=*/FALSE,\n" \
   "                                      /*suspend_caching=*/TRUE, pos_curr_token);\n" \
   "    scan_namespace_declaration_list(/*is_top_level=*/TRUE);\n", 1],
  # a definition after `threadprivate` of its declaration has no `thread_local`
  ["    if (variable_ptr->is_thread_local !=\n", "    if (!nfcxx_omp_thread_marked(variable_ptr, 0) && variable_ptr->is_thread_local !=\n", 1],
  ["      if (var->is_thread_local !=\n", "      if (!nfcxx_omp_thread_marked(var, 0) && var->is_thread_local !=\n", 1]])
# not OpenMP: EDG defines __x86_64__ itself where TARG_SUPPORTS_X86_64 is set, which it is on every host (below). On an arm64 host
# the macros are the host's (section 3), and --target=linux_x86_64 has __x86_64__ in its own table.
edit.call("sys_predef.c", [
  [/(?<=^  \} else if \(targ_supports_x86_64\) \{\n)/, "#if !defined(__aarch64__) /* nfcxx */\n", 1],
  [/^(?=  \} else \{\n    \/\* No macro definitions for the default \(32-bit version of the x86\n)/, "#endif /* !defined(__aarch64__) */\n", 1]])
# macOS (NFCXX_IR_TLS_WRAPPERS, scripts/pathb-dump.rb): each thread_local variable has a wrapper _ZTW, as in EDG's clang mode.
# The GNU scheme tests a weak undefined _ZTH, which ld64 refuses to link. be/nfcxx_ir.c (ir_tls_wrapper) prints the wrappers.
edit.call("cmd_line.c", [
  # nfcxx's -Wno-narrowing, --diag_warning=narrowing_conversion: the errors for a constant that does not fit too, as with gcc
  [/      err = set_severity_for_error_tag\(opt_start, severity,[^;]*;\n/,
   ->(m) { m[0] + "      if (!err && strcmp(opt_start, \"narrowing_conversion\") == 0) {\n" \
     "        (void)#{m[0][/set_severity_for_error_tag.*/m].sub("set_severity_for_error_tag(opt_start", "set_severity_for_error_number((int)ec_constant_narrowing_conversion")}" \
     "        (void)#{m[0][/set_severity_for_error_tag.*/m].sub("set_severity_for_error_tag(opt_start", "set_severity_for_error_number((int)ec_constant_narrowing_conversion_to_float")}" \
     "      }\n" }, 1],
  ["    all_thread_locals_have_wrappers = FALSE;\n",
   "    all_thread_locals_have_wrappers = getenv(\"NFCXX_IR_TLS_WRAPPERS\") != NULL && !C_mode(); /* nfcxx */\n", 1]])
# ... whose wrapper of a reference returns the address of the object it refers to (as clang's; EDG's: that of the reference)
edit.call("lower_init.c", [
  # an initialization in part of what is no whole variable is not zeroed by anything else. An arm of ?:, `b ? A{v} : A{v, w}`: zero the object
  ["  if (ipdp->indirect_through_variable || is_vla_type(entity_type)) {\n    /* We're partially initializing an aggregate through a pointer,\n",
   "  if (ipdp->indirect_through_variable || dip->master_entry != NULL || is_vla_type(entity_type)) {\n    /* We're partially initializing an aggregate through a pointer,\n", 1],
  # ... an element or a member, `A x[2] = {A{v}, A{w}};`: the rest is part of the constant that the whole variable starts with
  ["                                              &keep_constant,\n                                              options);\ndo_keep_constant:\n",
   "                                              &keep_constant,\n                                              options);\n" \
   "        if (dip->is_partially_initialized && variable == NULL && constant_to_keep != NULL && !ipdp->indirect_through_variable) keep_constant = TRUE;\n" \
   "do_keep_constant:\n", 1],
  # ... and a null pointer to data member in the rest is -1, not 0
  ["    (void)recompute_partially_initialized_flag(aggr_const, aggr_type);\n  }  /* if */\n  if (!array_or_vector) {\n    ipdp->not_this_candidate = FALSE;\n",
   "    (void)recompute_partially_initialized_flag(aggr_const, aggr_type);\n  }  /* if */\n" \
   "  if (!C_mode() && !dtor_case && !ipdp->indirect_through_variable && aggr_const->kind == (a_constant_repr_kind)ck_aggregate) {\n" \
   "    extern void fill_out_aggregate_ptr_to_data_member_initialization(a_constant_ptr constant);\n" \
   "    a_constant_ptr nfcxx_last = aggr_const->variant.aggregate.last_constant;\n" \
   "    fill_out_aggregate_ptr_to_data_member_initialization(aggr_const);\n" \
   "    if (aggr_const->variant.aggregate.last_constant != nfcxx_last) *keep_constant = TRUE;\n" \
   "  }  /* if */\n" \
   "  if (!array_or_vector) {\n    ipdp->not_this_candidate = FALSE;\n", 1],
  ["                                     (a_targ_size_t)0,\n                                     insert_location);\n        } else {\n          *keep_constant = TRUE;\n        }  /* if */\n      } else {\n        lower_dynamic_init_aggregate_constant(con_ptr, &ipd,\n",
   "                                     (a_targ_size_t)0,\n                                     insert_location);\n        } else {\n          *keep_constant = TRUE;\n" \
   "          if (!C_mode()) {\n            extern void fill_out_aggregate_ptr_to_data_member_initialization(a_constant_ptr constant);\n" \
   "            fill_out_aggregate_ptr_to_data_member_initialization(con_ptr);\n          }  /* if */\n" \
   "        }  /* if */\n      } else {\n        lower_dynamic_init_aggregate_constant(con_ptr, &ipd,\n", 1],
  # zero_automatic_temporary with a statement (lower_il.c below)
  ["void lower_temp_init(an_expr_node_ptr expr)\n",
   "void nfcxx_zero_temporary_at(a_variable_ptr temp_var, an_insert_location_ptr insert_location)\n{\n" \
   "  set_variable_address_taken(temp_var);\n" \
   "  insert_call_to_zero_entity(temp_var->type, TRUE, var_addr_expr(temp_var), (an_expr_node_ptr)NULL, (a_targ_size_t)0, insert_location);\n" \
   "  temp_var->init_kind = (an_init_kind)initk_none;\n}\n\nvoid lower_temp_init(an_expr_node_ptr expr)\n", 1],
  ["      wrapper_type = make_pointer_type(type_pointed_to(var->type));\n",
   "      wrapper_type = type_pointed_to(var->type);\n" \
   "      if (getenv(\"NFCXX_IR_TLS_WRAPPERS\") == NULL) wrapper_type = make_pointer_type(wrapper_type); /* nfcxx */\n", 1],
  ["      return_stmt->expr = add_cast(return_stmt->expr, wrapper_type);\n",
   "      if (getenv(\"NFCXX_IR_TLS_WRAPPERS\") != NULL) /* nfcxx */\n" \
   "        return_stmt->expr = rvalue_expr_for_lvalue(add_indirection_to_node(\n" \
   "                              add_cast(return_stmt->expr, make_pointer_type(wrapper_type))));\n" \
   "      else\n" \
   "        return_stmt->expr = add_cast(return_stmt->expr, wrapper_type);\n", 1]])
# whether objects of a class are copied by code (nfcxx_omp_class_marked)
edit.call("class_decl.c", [
  [%(#include "ms_attrib.h"\n), %(#include "ms_attrib.h"\n#define NFCXX_OMP_CLASSES 1\n#{inc}), 1],
  ["    wrapup_standard_layout_flag(class_type);\n",
   "    wrapup_standard_layout_flag(class_type);\n" \
   "    if (nfcxx_openmp_on() && !C_mode() && !is_template_dependent_type(class_type))\n" \
   "      nfcxx_omp_mark_class(class_type);\n", 1],
  ["      } while (curr_token != tok_rbrace && curr_token != tok_end_of_source);\n      /* Check that a non-empty",
   "      } while (nfcxx_omp_at_end(), curr_token != tok_rbrace && curr_token != tok_end_of_source);\n      /* Check that a non-empty", 1]])
# arm64 hosts (NFCXX_IR_VA_LIST, scripts/pathb-dump.rb): va_list is AAPCS64's struct std::__va_list on Linux, char * on macOS. EDG has
# both, and chooses by its target, which is x86-64 here.
edit.call("sys_predef.c", [
  ["    if (target_is_arm_based() && !ms_compat) {\n",
   "    const char *nfcxx_va = getenv(\"NFCXX_IR_VA_LIST\");\n" \
   "    if ((target_is_arm_based() || (nfcxx_va != NULL && strcmp(nfcxx_va, \"aapcs64\") == 0)) && !ms_compat) {\n", 1],
  ["    } else if (target_is_x86_based() && target_is_64_bits() && !ms_compat &&\n",
   "    } else if (nfcxx_va == NULL && target_is_x86_based() && target_is_64_bits() && !ms_compat &&\n", 1]], patched: true)
edit.call("class_decl.c", [
  ["a_type_ptr make_va_list_tag_type(void)\n",
   "/* nfcxx: EDG's ARM64 __va_list */\n" \
   "static a_boolean nfcxx_arm_va_list(void) { return target_is_arm_based() || getenv(\"NFCXX_IR_VA_LIST\") != NULL; }\n" \
   "#define target_is_arm_based() nfcxx_arm_va_list()\n#define target_is_x86_based() (!nfcxx_arm_va_list())\n" \
   "a_type_ptr make_va_list_tag_type(void)\n", 1],
  ["}  /* make_va_list_tag_type */\n", "}  /* make_va_list_tag_type */\n#undef target_is_arm_based\n#undef target_is_x86_based\n", 1]], patched: true)
edit.call("templates.c", [
  [%(#include "layout.h"\n), %(#include "layout.h"\n#include "overload.h"\n#define NFCXX_OMP_TEMPLATES 1\n#{inc}\nBEGIN_EDG_NAMESPACE\n) +
   "void nfcxx_omp_declarator(void);\nvoid nfcxx_omp_template_held(a_pending_pragma_list **bound);\nvoid nfcxx_omp_cannot_bind(int keep);\nvoid nfcxx_omp_instantiated(a_routine_ptr r);\nvoid nfcxx_omp_instance_variants(void);\nEND_EDG_NAMESPACE\n", 1],
  # The substitution of a function type stops at its first failure (CWG 1227): a trailing return type after a parameter that failed can hold what
  # is an error outside the immediate context (asio's `post(io_context &, f)` before C++20).
  ["        if (!is_partial_order_check && rtsp->trailing_return_type) {\n          new_return_type = copy_return",
   "        if (!is_partial_order_check && rtsp->trailing_return_type && *copy_error) {\n          new_return_type = error_type();\n" \
   "        } else if (!is_partial_order_check && rtsp->trailing_return_type) {\n          new_return_type = copy_return", 1],
  [/^a_symbol_ptr find_template_variable\(/,
   "/* Whether the declared type of the primary template has no valid substitution of the arguments. A partial specialization has its own type. */\n" \
   "static a_boolean nfcxx_variable_type_fails(a_symbol_ptr template_sym, a_template_symbol_supplement_ptr tssp, a_template_arg_ptr args)\n{\n" \
   "  a_template_ptr templ = tssp->il_template_entry;\n  a_variable_ptr proto;\n  a_boolean copy_error = FALSE;\n  a_ctws_state state;\n" \
   "  if (templ == NULL || tssp->partial_specializations != NULL) return FALSE;\n" \
   "  proto = templ->prototype_instantiation.variable;\n" \
   "  if (proto == NULL || proto->type == NULL || !is_template_dependent_type(proto->type) || proto->declared_with_auto_type_specifier ||\n" \
   "      proto->declared_with_decltype_auto || proto->declared_with_class_template_placeholder) return FALSE;\n" \
   "  init_ctws_state(&state);\n" \
   "  (void)copy_type_with_substitution(proto->type, args, templ_params_of(template_sym), &pos_curr_token, CTWS_NO_OPTIONS, &copy_error, &state);\n" \
   "  return copy_error;\n}\n\na_symbol_ptr find_template_variable(", 1],
  # A variable template specialization whose type has no valid substitution is a substitution failure where it is named, not an error in its
  # declaration (range-v3's `concepts::requires_<B>`, of type `enable_if_t<B, int>`).
  ["                                           list_for_instantiation, diagnose)) {\n      err = TRUE;\n    }  /* if */\n    if (err) {\n      if (list_copied) {\n        free_template_arg_list(list_for_instantiation);\n      }  /* if */\n      free_template_arg_list(*new_templ_arg_list);\n      *new_templ_arg_list = NULL;\n      goto done;",
   "                                           list_for_instantiation, diagnose)) {\n      err = TRUE;\n" \
   "    } else if (!is_nonreal && !diagnose && nfcxx_variable_type_fails(template_sym, tssp, list_for_instantiation)) {\n      err = TRUE;\n" \
   "    }  /* if */\n    if (err) {\n      if (list_copied) {\n        free_template_arg_list(list_for_instantiation);\n      }  /* if */\n      free_template_arg_list(*new_templ_arg_list);\n      *new_templ_arg_list = NULL;\n      goto done;", 1],
  # `template <class D> constexpr decltype(H<int>::table) H<int, D>::table;`, which C++11 needs for a constexpr array of a template (dragonbox,
  # in yaml-cpp): the member's own type says array<int, hi - lo + 1>, with a size that depends for EDG and not for gcc and clang. Both types
  # are of one template and one of them depends, so an instance tells whether they agree.
  ["  } else if (!is_initial_decl &&\n             var != NULL &&\n             !types_are_redecl_compatible(dps->type, var->type)) {\n",
   "  } else if (!is_initial_decl &&\n             var != NULL &&\n             !types_are_redecl_compatible(dps->type, var->type) &&\n" \
   "             !nfcxx_constexpr_member_again(dps, var)) {\n", 1],
  [/^static[^;{}]*\bvariable_template_declaration\(/,
   ->(m) { "static a_boolean nfcxx_constexpr_member_again(a_decl_parse_state *dps, a_variable_ptr var)\n{\n" \
     "  a_type_ptr a = skip_typerefs(dps->type), b = skip_typerefs(var->type);\n" \
     "  a_symbol_ptr s, t;\n" \
     "  if ((dps->dso_flags & DSO_CONSTEXPR) == 0 || !var->is_constexpr || !var->initializer_in_class) return FALSE;\n" \
     "  if (!is_immediate_class_type(a) || !is_immediate_class_type(b) || is_template_dependent_type(a) == is_template_dependent_type(b)) return FALSE;\n" \
     "  s = symbol_for(a);\n  t = symbol_for(b);\n" \
     "  if (s == NULL || t == NULL) return FALSE;\n" \
     "  s = s->variant.class_struct_union.extra_info->class_template;\n  t = t->variant.class_struct_union.extra_info->class_template;\n" \
     "  return s != NULL && t != NULL && primary_template_of(s) == primary_template_of(t);\n}\n\n" + m[0] }, 1],
  # `declare variant` as an attribute after `template <...>` or after the declarator's name
  ["  state->is_template_rescan = !is_initial_decl;\n  state->prefix_attributes = scan_attributes(al_prefix);\n",
   "  state->is_template_rescan = !is_initial_decl;\n  nfcxx_omp_declarator();\n  state->prefix_attributes = scan_attributes(al_prefix);\n", 1],
  ["  /* Issue a diagnostic if there are any unapplied pragmas at this point. */\n  cannot_bind_to_curr_construct();\n",
   "  /* Issue a diagnostic if there are any unapplied pragmas at this point. */\n  nfcxx_omp_cannot_bind(1);\n", 1],
  ["  /* Pragmas cannot bind to explicit instantiations. */\n  cannot_bind_to_curr_construct();\n",
   "  /* Pragmas cannot bind to explicit instantiations. */\n  nfcxx_omp_cannot_bind(0);\n", 1],
  ["  instantiation_mode = saved_instantiation_mode;\n  db_exit();\n}  /* explicit_instantiation */\n",
   "  instantiation_mode = saved_instantiation_mode;\n  nfcxx_omp_instance_variants();\n  db_exit();\n}  /* explicit_instantiation */\n", 1],
  ["      if (new_sym != NULL) {\n        dps->sym = new_sym;\n",
   "      if (new_sym != NULL) {\n        dps->sym = new_sym;\n" \
   "        if (!is_pragma) nfcxx_omp_instantiated(new_sym->variant.routine.ptr);\n", 1],
  ["    a_boolean	saved_pragmas = FALSE;\n",
   "    a_boolean	saved_pragmas = FALSE;\n    nfcxx_omp_template_held(&decl_state->pragmas_bound_to_template);\n", 1],
  ["      template_and_inline_entity_wrapup_for_trans_unit(/*do_inline=*/TRUE);\n",
   "      template_and_inline_entity_wrapup_for_trans_unit(/*do_inline=*/TRUE);\n" \
   "      if (nfcxx_omp_undefined_variants()) additional_instantiation_wrapup_required = tup->additional_instantiation_wrapup_required = TRUE;\n", 1],
  ["             var->is_thread_local !=\n", "             !nfcxx_omp_thread_marked(var, 0) && var->is_thread_local !=\n", 1],
  ["        } else if (var->is_thread_local !=\n", "        } else if (!nfcxx_omp_thread_marked(var, 0) && var->is_thread_local !=\n", 1]])
edit.call("lower_il.c", [
  ["static void lower_return_statement(a_statement_ptr statement)\n",
   "void nfcxx_zero_temporary_at(a_variable_ptr temp_var, an_insert_location_ptr insert_location);\n" \
   "static void lower_return_statement(a_statement_ptr statement)\n", 1],
  # (before the stores of the members that have an initializer, when only the rest is zero: `return {v};`)
  ["      an_init_pos_descr ipd;\n      temp_var = NULL;\n      if (rtsp->value_returned_as_parameter) {\n",
   "      an_init_pos_descr ipd;\n      an_insert_location nfcxx_block_start;\n      temp_var = NULL;\n      if (rtsp->value_returned_as_parameter) {\n", 1],
  ["      turn_branch_into_block(statement, &insert_location, &return_statement);\n      make_block = FALSE;\n      lower_dynamic_init(dip, &ipd,\n",
   "      turn_branch_into_block(statement, &insert_location, &return_statement);\n      nfcxx_block_start = insert_location;\n      make_block = FALSE;\n      lower_dynamic_init(dip, &ipd,\n", 1],
  ["static void fill_out_aggregate_ptr_to_data_member_initialization(\n", "void fill_out_aggregate_ptr_to_data_member_initialization(\n", 1],
  # `return T();`: a temporary that ends up initialized to zero, or in part, has code for it, as in lower_temp_init. It was returned with what the stack had.
  ["          add_stmk_init_for_temp_init(temp_var, dip);\n        }  /* if */\n      }  /* if */\n    }  /* if */\n  } else if (!rtsp->value_returned_by_cctor &&\n",
   "          add_stmk_init_for_temp_init(temp_var, dip);\n        }  /* if */\n" \
   "        if (temp_var->init_kind == (an_init_kind)initk_zero && !var_has_static_or_thread_storage_duration(temp_var)) {\n" \
   "          nfcxx_zero_temporary_at(temp_var, &nfcxx_block_start);\n        }  /* if */\n" \
   "      }  /* if */\n    }  /* if */\n  } else if (!rtsp->value_returned_by_cctor &&\n", 1],
  # __attribute__((cleanup)) with -fno-exceptions (attribute.c below): the regions tell be/nfcxx_ir.c where a path leaves the scope of an object
  ["  lower_top_level_scope(scope, memory_region);\n}  /* lower_function_scope */\n",
   "  { extern int nfcxx_cleanup_seen;\n    a_boolean nfcxx_was = exceptions_enabled;\n    if (nfcxx_cleanup_seen && !C_mode()) exceptions_enabled = TRUE;\n" \
   "    lower_top_level_scope(scope, memory_region);\n    exceptions_enabled = nfcxx_was;\n  }\n}  /* lower_function_scope */\n", 1],
  # the value of a thread_local reference is what its wrapper returns (lower_init.c above)
  ["    new_expr = make_call_node(wrapper, (an_expr_node_ptr)NULL);\n    check_assertion(!new_expr->is_lvalue);\n",
   "    new_expr = make_call_node(wrapper, (an_expr_node_ptr)NULL);\n    check_assertion(!new_expr->is_lvalue);\n" \
   "    if (is_reference_type(var->type) && getenv(\"NFCXX_IR_TLS_WRAPPERS\") != NULL) { /* nfcxx */\n" \
   "      check_assertion(!expr->is_lvalue);\n" \
   "      overwrite_node(expr, new_expr);\n" \
   "      return;\n" \
   "    }  /* if */\n", 1],
  # `x = x` stays an assignment when x is volatile (the write is the program's), or with OpenMP (lastprivate(conditional: x))
  [%(#include "sys_predef.h"\n), %(#include "sys_predef.h"\n#{inc}), 1],
  ["               is_variable_node(child) &&\n               evaluates_to_variable(child->next, node_variable(child))) {\n",
   "               is_variable_node(child) &&\n               !nfcxx_openmp_on() && !is_volatile_qualified_type(node_variable(child)->type) &&\n" \
   "               evaluates_to_variable(child->next, node_variable(child))) {\n", 1],
  # `complex float += complex double` in C++ took the bytes of the operand and of the result where a conversion belongs
  ["      if (C_mode()) {\n        lower_c99_cast(node);\n      }  /* if */\n",
   "      if (C_mode()) {\n        lower_c99_cast(node);\n" \
   "      } else if (is_complex_type(node->variant.operation.operands->type) || is_complex_type(new_type)) {\n" \
   "        lower_c99_complex_cast(node);\n      }  /* if */\n", 1]])
# a member of a local class of a function template's instance is a templated entity as well: a constexpr one that cannot be constant is no error (fmt)
edit.call("il.h", [
  ["#define rout_is_real_template_instance(rp)                              \\\n  (((rp)",
   "extern a_boolean nfcxx_local_to_instance(a_routine_ptr rp);\n#define rout_is_real_template_instance(rp)                              \\\n  (nfcxx_local_to_instance(rp) || ((rp)", 1]])
edit.call("decls.c", [
  ["a_boolean check_constexpr_routine_def_type(a_routine_ptr      rp,\n", <<~C + "a_boolean check_constexpr_routine_def_type(a_routine_ptr      rp,\n", 1]], patched: true)
  a_boolean nfcxx_local_to_instance(a_routine_ptr rp)
  {
    a_type_ptr c = rp->source_corresp.is_local_to_function ? parent_class_or_null(rp) : NULL;
    while (c != NULL && c->source_corresp.is_class_member) c = parent_class_of(c);
    return c != NULL && c->source_corresp.enclosing_routine != NULL &&
           rout_is_real_template_instance(c->source_corresp.enclosing_routine);
  }

C
# a byte of a narrow string or character constant that is not UTF-8 is itself, as in gcc (strings of EUC-JP or Latin-1 text)
edit.call("literals.c", [
  [/        conv_line_loc_to_source_pos\(lptr, &error_position\);\n        diagnostic\(state->warn_on_invalid_conversion \? es_warning\n *: es_discretionary_error,\n *ec_bad_multibyte_char\);\n        lptr \+= \(a_ptrdiff\)numch - 1;\n        targ_ch = '\?';\n/,
   "        state->remaining_char_count = numch - 1;\n", 1]])
# GCC's nested functions in C (be/nfcxx_nested.h): a function body in a block, and the variables around it in that body
nest = %(#include "nfcxx_nested.h"\n)
edit.call("decls.c", [
  [%(#include "ms_attrib.h"\n), %(#include "ms_attrib.h"\n#{nest}), 1],
  ["  if (state->function_definition_allowed || out_of_class_redecl) {\n",
   "  a_boolean nfcxx_in_block = !state->function_definition_allowed && !state->is_old_style_param_decl && nfcxx_nested_place() &&\n" \
   "    (curr_token == tok_lbrace || (func_info->param_id_list != NULL && is_function_type(state->type) &&\n" \
   "      !rout_type_supp(skip_typerefs(state->type))->prototyped && is_decl_start(IDS_REAL_DECLARATOR_ALLOWED)));\n" \
   "  if (nfcxx_in_block && (state->storage_class == (a_storage_class)sc_unspecified ||\n" \
   "                         state->storage_class == (a_storage_class)sc_auto)) state->storage_class = (a_storage_class)sc_static;\n" \
   "  if (state->function_definition_allowed || out_of_class_redecl || nfcxx_in_block) {\n", 1],
  # `auto int f(int);` declares one that is defined later in the block
  ["    if ((state->storage_class != (a_storage_class)sc_unspecified &&\n         state->storage_class != (a_storage_class)sc_extern &&\n",
   "    *nfcxx_nested_auto() = nfcxx_nested_place() && state->declared_storage_class == (a_storage_class)sc_auto;\n" \
   "    if (*nfcxx_nested_auto()) state->storage_class = (a_storage_class)sc_static;\n" \
   "    if ((state->storage_class != (a_storage_class)sc_unspecified &&\n         state->storage_class != (a_storage_class)sc_extern &&\n", 1],
  ["       scope_stack[decl_scope_level].kind == (a_scope_kind)sck_block) &&\n      state->storage_class != (a_storage_class)sc_unspecified &&\n",
   "       scope_stack[decl_scope_level].kind == (a_scope_kind)sck_block) &&\n      !*nfcxx_nested_auto() &&\n" \
   "      state->storage_class != (a_storage_class)sc_unspecified &&\n", 1],
  # no linkage: the symbol is the block's
  ["    if (idlbp->func_info != NULL ||\n        idlbp->storage_class == (a_storage_class)sc_extern) {\n",
   "    if ((idlbp->func_info != NULL && !nfcxx_nested_own(idlbp->func_info->is_definition)) ||\n" \
   "        idlbp->storage_class == (a_storage_class)sc_extern) {\n", 1],
  ["  if (is_error_locator(*idlbp->locator)) {\n    /* Symbol is compiler-generated as a result of an error, so there are\n",
   "  if (is_function && nfcxx_nested_own(idlbp->func_info->is_definition)) {\n" \
   "    idlbp->linked_symbol = nfcxx_nested_prior(idlbp->locator->symbol_header);\n" \
   "    idlbp->linkage = idlbp->linked_symbol != NULL ? idl_internal : idl_none;\n" \
   "  } else if (is_error_locator(*idlbp->locator)) {\n    /* Symbol is compiler-generated as a result of an error, so there are\n", 1]], patched: true)
edit.call("func_def.c", [
  [%(#include "layout.h"\n), %(#include "layout.h"\n#{nest}), 1],
  ["    flags = SFB_NO_FLAGS;\n    if ((dps->dso_flags & DSO_HAS_EXPLICIT_TYPE_SPECIFIER) == 0) {\n",
   "    flags = SFB_NO_FLAGS;\n    if (nfcxx_nested_place()) flags |= SFB_NEW_STRUCT_STMT_STACK_REQUIRED;\n    nfcxx_nested_note(routine_ptr);\n" \
   "    if ((dps->dso_flags & DSO_HAS_EXPLICIT_TYPE_SPECIFIER) == 0) {\n", 1]])
# "used before it is set" looks for labels and loops in the function; the variable is another one's
edit.call("symbol_ref.c", [
  [%(#include "symbol_ref.h"\n), %(#include "symbol_ref.h"\n#{nest}), 1],
  ["              if (ssep->kind == (a_scope_kind)sck_function) {\n                /* A reference to a local variable from within a quasi",
   "              if (ssep->kind == (a_scope_kind)sck_function && nfcxx_nested_find(ssep->assoc_routine) != NULL &&\n" \
   "                  ssep->number != sym_ptr->decl_scope) {\n                suppress_warning = TRUE;\n                break;\n              }\n" \
   "              if (ssep->kind == (a_scope_kind)sck_function) {\n                /* A reference to a local variable from within a quasi", 1]])
# `__label__ x;` alone is no use of x
edit.call("scope_stk.c", [
  ["        if (!sym->defined) {\n          /* A label that was used but never defined. */\n",
   "        if (!sym->defined && (sym->referenced || !C_mode() || !gnu_mode)) {\n          /* A label that was used but never defined. */\n", 1],
  # an `auto` declaration without its definition
  ["          if (tip != NULL && !tip->explicit_instantiation) {\n            an_error_severity severity = es_discretionary_error;\n",
   "          if (C_mode() && gnu_mode && (scope_kind == (a_scope_kind)sck_block || scope_kind == (a_scope_kind)sck_function))\n" \
   "            pos_sy_error(ec_never_defined, &sym->decl_position, sym);\n" \
   "          if (tip != NULL && !tip->explicit_instantiation) {\n            an_error_severity severity = es_discretionary_error;\n", 1]], patched: true)
# the size of a variable-length array around it is found when the function around it is lowered, which is after the nested one
# `int += pointer` in C (above), as `bool += pointer` in C++
edit.call("il.c", [["    if (is_bool_type(operation_type)) operation_type = op2_type;\n",
                    "    if (!is_pointer_type(operation_type) && is_pointer_type(op2_type)) operation_type = op2_type;\n", 1]], patched: false)
edit.call("il.c", [["  check_assertion_str(vlap != NULL, \"find_vla_dimension: not found\");\n",
                    "  if (vlap == NULL && C_mode() && gnu_mode) pos_catastrophe(ec_ref_to_nested_function_var, &error_position);\n" \
                    "  check_assertion_str(vlap != NULL, \"find_vla_dimension: not found\");\n", 1]], patched: true)
# GCC's integer _Complex types (be/nfcxx_cint.h): more kinds of parts for a complex type
cint = %(#include "nfcxx_cint.h"\n)
kinds = %w[char schar uchar short ushort int uint long ulong llong ullong].map { |k| "  fk_ci_#{k},\n" }.join
edit.call("il_def.h", [
  ["  fk_std_float128,\n  fk_last\t\t/* Must be last. */\n",
   "  fk_std_float128,\n  /* integer parts, of a tk_complex type only (nfcxx_cint.h) */\n  fk_ci_first,\n" \
   "#{kinds.sub("  fk_ci_char,", "  fk_ci_char = fk_ci_first,")}  fk_last\t\t/* Must be last. */\n", 1],
  ["#define is_extended_flt_kind(fk) (fk != (a_float_kind)fk_last && \\\n",
   "#define is_cint_kind(fk) ((int)(fk) >= (int)fk_ci_first && (int)(fk) < (int)fk_last)\n" \
   "#define is_extended_flt_kind(fk) (fk != (a_float_kind)fk_last && !is_cint_kind(fk) && \\\n", 1]])
edit.call("il.c", [
  # C++26 lets a reference bound to a local variable be constant, but not one bound to a part of what another reference refers to: the constant
  # `p.s`, of a reference `p`, has p itself as its base. `S &s = p.s;` was the address of the pointer that p is, plus the offset of s.
  ["  if (constant_is(con, ck_address) && cpp26_mode) {\n",
   "  if (constant_is(con, ck_address) && cpp26_mode && !address_con_is_unknown_object(con)) {\n", 1],
  [%(#include "sys_predef.h"\n), %(#include "sys_predef.h"\n#{cint}), 1],
  ["  if (float_types[kind] != NULL) {\n", "  if (is_cint_kind(kind)) return integer_type(nfcxx_cint_int(kind));\n  if (float_types[kind] != NULL) {\n", 1],
  ["  if (imaginary_types[kind] != NULL) {\n", "  if (is_cint_kind(kind)) return NULL;\n  if (imaginary_types[kind] != NULL) {\n", 1]], patched: true)
edit.call("lookup.c", [
  # `template <class X> using F = invoke<X, T>; template <class S> using invoke = F<S>;` in a class template: F's name is the
  # invoke outside the class, as at its definition, also when F is scanned again for an instance, where the member is there
  # (meta). The check was there, without the number to compare with: the class is looked in before the instantiation scope.
  ["      if (instance_sym != NULL && symbol_is(instance_sym, sk_type)) {\n        lookup_state->check_decl_seq = TRUE;\n",
   %q~      if (instance_sym != NULL && symbol_is(instance_sym, sk_type)) {
        a_symbol_ptr  alias_sym = instantiation_ssep->template_sym;
        lookup_state->check_decl_seq = TRUE;
        if (lookup_state->decl_seq == NO_DECL_SEQUENCE_NUMBER &&
            !lookup_state->is_linkage_lookup &&
            !lookup_state->is_friend_lookup &&
            alias_sym != NULL && alias_sym->is_class_member &&
            is_alias_template_symbol(alias_sym) &&
            (kind == (a_scope_kind)sck_class_reactivation ||
             kind == (a_scope_kind)sck_class_struct_union) &&
            ssep->assoc_type == sym_parent_class(alias_sym)) {
          lookup_state->decl_seq = alias_sym->decl_seq;
        }  /* if */
~, 1]])
edit.call("types.c", [
  [%(#include "trans_corresp.h"\n), %(#include "trans_corresp.h"\n#{cint}), 1],
  # A pointer to a function is no void * in g++ and clang (an error there, a warning here): traits ask for it (range-v3)
  ["            } else if (!suppress_extensions &&\n                       dest_of_ptr_cast_big_enough(source_type, dest_type)) {\n",
   "            } else if (!suppress_extensions && !gpp_mode &&\n                       dest_of_ptr_cast_big_enough(source_type, dest_type)) {\n", 1],
  # The variable of a structured binding may be bound to a reference member (the `node &second` of an iterator's pair), whose object
  # is of any derived class: a virtual call through it is not a call of the static type's function.
  ["  if (con_is_exact_addr_of_variable(constant, &var,\n                                    /*array_decay_allowed=*/TRUE)) {\n",
   "  if (con_is_exact_addr_of_variable(constant, &var,\n                                    /*array_decay_allowed=*/TRUE) &&\n      !var->is_struct_binding) {\n", 1],
  ["        complete_object_type = node_variable(node)->type;\n        break;\n",
   "        if (node_variable(node)->is_struct_binding) {\n          suppress_subtree_walk = TRUE;\n          break;\n        }\n" \
   "        complete_object_type = node_variable(node)->type;\n        break;\n", 1],
  ["        size = flt_type_size[(int)type_ptr->variant.float_kind];\n        switch (type_ptr->variant.float_kind) {\n",
   "        if (is_cint_kind(type_ptr->variant.float_kind)) {\n" \
   "          get_integer_size_and_alignment(nfcxx_cint_int(type_ptr->variant.float_kind), &size, &alignment);\n" \
   "          size *= 2;\n          break;\n        }\n" \
   "        size = flt_type_size[(int)type_ptr->variant.float_kind];\n        switch (type_ptr->variant.float_kind) {\n", 1],
  # g++ has no narrowing between complex types
  ["    } else if (source_type->kind != dest_type->kind &&\n               (is_nonreal_floating(source_type) ||\n",
   "    } else if ((source_type->kind != dest_type->kind || gpp_mode) &&\n               (is_nonreal_floating(source_type) ||\n", 1]])
edit.call("target.c", [
  [%(#include "target_map.h"\n), %(#include "target_map.h"\n#{cint}), 2],
  ["  float_field_alignments[(int)fk_std_float128] = targ_float128_field_alignment;\n",
   "  float_field_alignments[(int)fk_std_float128] = targ_float128_field_alignment;\n" \
   "  for (int ci = (int)fk_ci_first; ci < (int)fk_last; ++ci) float_field_alignments[ci] = int_field_alignments[(int)nfcxx_cint_int(ci)];\n", 1]])
# constants: the floating operations of float_pt.c on such parts
two = lambda do |op|
  "  if (is_cint_kind(kind)) {\n    nfcxx_cint_op(kind, '#{op}', value_1, value_2, result);\n    *err = *depends_on_fp_mode = FALSE;\n    return;\n  }\n"
end
body = ->(head) { /^#{head}\([^{;]*?\)\n\/\*[^{]*?\n\*\/\n\{\n\K/ }
edit.call("float_pt.c", [
  [%(#include "folding.h"\n), %(#include "folding.h"\n#{cint}), 1],
  [body["void fp_add"], two["+"], 1], [body["void fp_subtract"], two["-"], 1], [body["void fp_multiply"], two["*"], 1],
  [body["void fp_negate"],
   "  if (is_cint_kind(kind)) {\n    nfcxx_cint_put(kind, 0 - nfcxx_cint_get(value_1), result);\n    *err = *depends_on_fp_mode = FALSE;\n    return;\n  }\n", 1],
  [body["void fp_change_kind"],
   "  if (is_cint_kind(old_kind) && is_cint_kind(new_kind)) {\n    nfcxx_cint_put(new_kind, nfcxx_cint_get(old_value), new_value);\n" \
   "    *err = *depends_on_fp_mode = FALSE;\n    return;\n  }\n", 1],
  [body["void fp_host_large_integer_to_float"],
   "  if (is_cint_kind(kind)) {\n    nfcxx_cint_put(kind, (unsigned long long)int_value, float_value);\n    *err = FALSE;\n    return;\n  }\n", 1],
  [body["void fp_host_large_unsigned_to_float"],
   "  if (is_cint_kind(kind)) {\n    nfcxx_cint_put(kind, (unsigned long long)unsigned_value, float_value);\n    *err = FALSE;\n    return;\n  }\n", 1],
  # to and from the floating value that the others compute with; out of range: the nearest, as gcc
  [body["a_host_fp_value fetch_host_fp_value"],
   "  if (is_cint_kind(kind)) {\n    a_host_fp_value ci;\n    unsigned long long v = nfcxx_cint_get(float_value);\n" \
   "#if USE_SOFTFLOAT\n    if (nfcxx_cint_signed(kind)) i64_to_f128M((int64_t)v, &ci);\n    else ui64_to_f128M((uint64_t)v, &ci);\n" \
   "#else\n    ci = nfcxx_cint_signed(kind) ? (a_host_fp_value)(long long)v : (a_host_fp_value)v;\n#endif\n    return ci;\n  }\n", 1],
  [body["static void store_host_fp_value"],
   "  if (is_cint_kind(kind)) {\n    int bits = (int)nfcxx_cint_size(kind) * 8, sg = nfcxx_cint_signed(kind);\n" \
   "    unsigned long long v, top = ~0ULL >> (64 - bits + sg), low = sg ? ~top : 0;\n    a_host_fp_value t, l;\n" \
   "#if USE_SOFTFLOAT\n    ui64_to_f128M((uint64_t)top, &t);\n    if (sg) i64_to_f128M((int64_t)low, &l);\n    else ui64_to_f128M(0, &l);\n" \
   "    if (f128M_eq(&temp, &temp) == 0) v = 0;\n    else if (f128M_le(&t, &temp)) v = top;\n    else if (f128M_le(&temp, &l)) v = low;\n" \
   "    else v = sg ? (unsigned long long)f128M_to_i64_r_minMag(&temp, FALSE) : (unsigned long long)f128M_to_ui64_r_minMag(&temp, FALSE);\n" \
   "#else\n    t = (a_host_fp_value)top;\n    l = sg ? (a_host_fp_value)(long long)low : 0;\n" \
   "    v = temp != temp ? 0 : temp >= t ? top : temp <= l ? low : sg ? (unsigned long long)(long long)temp : (unsigned long long)temp;\n#endif\n" \
   "    nfcxx_cint_put(kind, v, float_value);\n    return;\n  }\n", 1],
  [body["void cx_divide"],
   "  if (is_cint_kind(kind)) {\n    *err = !nfcxx_cint_divide(kind, value_1, value_2, result);\n    *depends_on_fp_mode = FALSE;\n    return;\n  }\n", 1],
  # std::bfloat16_t, which EDG keeps as a float: rounded to its 8 bits of significand (to nearest, ties to even), as every operation is
  ["static void conv_host_fp_to_float16(a_host_fp_value temp,\n",
   "static float nfcxx_round_bfloat16(float f)\n{\n  unsigned int u;\n  memcpy(&u, &f, sizeof(u));\n" \
   "  if ((u & 0x7f800000) != 0x7f800000) u += 0x7fff + (u >> 16 & 1);\n  u &= 0xffff0000;\n  memcpy(&f, &u, sizeof(f));\n  return f;\n}\n\n" \
   "static void conv_host_fp_to_float16(a_host_fp_value temp,\n", 1],
  ["      conv_host_fp_to_float(temp, err, &float_temp);\n      if (!*err) {\n        (void)memcpy((char *)float_value, (char *)&float_temp, sizeof(float));\n",
   "      conv_host_fp_to_float(temp, err, &float_temp);\n      if (!*err) {\n        if (kind == fk_std_bfloat16) {\n" \
   "          float half = nfcxx_round_bfloat16(float_temp);\n          a_host_fp_value back;\n          int order;\n" \
   "          unsigned int u, h;\n          memcpy(&u, &float_temp, sizeof(u));\n" \
   "#if USE_SOFTFLOAT\n          softfloat32_t soft_temp;\n          soft_temp.hard = float_temp;\n          f32_to_f128M(soft_temp.soft, &back);\n" \
   "          order = f128M_lt(&back, &temp) ? 1 : f128M_lt(&temp, &back) ? -1 : 0;\n" \
   "#else\n          back = float_temp;\n          order = back < temp ? 1 : temp < back ? -1 : 0;\n#endif\n" \
   "          /* the float is a tie, but the value it was rounded from is not */\n" \
   "          if ((u & 0xffff) == 0x8000 && order != 0) {\n            h = u & 0xffff0000;\n" \
   "            if ((order > 0) == !(u >> 31)) h += 0x10000;\n            memcpy(&half, &h, sizeof(half));\n          }\n" \
   "          float_temp = half;\n        }\n" \
   "        (void)memcpy((char *)float_value, (char *)&float_temp, sizeof(float));\n", 1],
  ["      res = read_float((unsigned char *)&float_value_temp, str,\n                       (int)strlen(str));\n",
   "      res = read_float((unsigned char *)&float_value_temp, str,\n                       (int)strlen(str));\n      if (kind == fk_std_bfloat16) {\n" \
   "        float half;\n        memcpy(&half, &float_value_temp, sizeof(half));\n        half = nfcxx_round_bfloat16(half);\n" \
   "        memcpy(&float_value_temp, &half, sizeof(half));\n      }\n", 1],
  ["  *inexact = FALSE;\n  /* Convert the string into a mantissa and exponent. */\n",
   "  if (kind == fk_std_bfloat16) {\n    fp_hex_string_to_float((a_float_kind)fk_float, str, float_value, err, inexact);\n" \
   "    if (!*err) {\n      float whole, half;\n      memcpy(&whole, float_value, sizeof(whole));\n      half = nfcxx_round_bfloat16(whole);\n" \
   "      if (half != whole) *inexact = TRUE;\n      memcpy(float_value, &half, sizeof(half));\n    }\n    return;\n  }\n" \
   "  *inexact = FALSE;\n  /* Convert the string into a mantissa and exponent. */\n", 1],
  # only for the 0 and 1 of set_complex_constant
  [body["void fp_string_to_float"],
   "  if (is_cint_kind(kind)) {\n    nfcxx_cint_put(kind, (unsigned long long)atoi(str), float_value);\n    *err = FALSE;\n    return;\n  }\n", 1]])
# A base class cast of an address that the constant evaluation took for an object of another class (the captured reference of a lambda that is
# tried as a constant expression, protobuf's descriptor visitor) is not a constant: it was an internal error.
edit.call("folding.c", [
  ["          if (prev_base == NULL) {\n            spp->variant.base_class = base_class;\n          } else {\n            spp->variant.base_class = corresponding_base_class(\n",
   "          if (prev_base == NULL) {\n            spp->variant.base_class = base_class;\n          } else {\n" \
   "            a_base_class_ptr nfcxx_bcp = base_classes_of(prev_base->derived_class);\n" \
   "            while (nfcxx_bcp != NULL && !same_entities(nfcxx_bcp->type, base_class->type)) nfcxx_bcp = nfcxx_bcp->next;\n" \
   "            if (nfcxx_bcp == NULL && !same_entities(base_class->derived_class, prev_base->derived_class)) {\n" \
   "              *did_not_fold = TRUE;\n              break;\n            }\n" \
   "            spp->variant.base_class = corresponding_base_class(\n", 1],
  [%(#include "lower_name.h"\n), %(#include "lower_name.h"\n#{cint}), 1],
  ["    check_assertion(constant_is(part, ck_float));\n    cx_val->real = part->variant.float_value;\n",
   "    check_assertion(constant_is(part, ck_float) || constant_is(part, ck_integer));\n    cx_val->real = nfcxx_cint_part(part);\n", 1],
  ["    check_assertion(part != NULL && constant_is(part, ck_float));\n    cx_val->imag = part->variant.float_value;\n",
   "    check_assertion(part != NULL && (constant_is(part, ck_float) || constant_is(part, ck_integer)));\n    cx_val->imag = nfcxx_cint_part(part);\n", 1],
  ["  *err_code = ec_no_error;\n  *err_severity = es_warning;\n\n  is_signed = int_constant_is_signed(new_constant);\n",
   "  *err_code = ec_no_error;\n  *err_severity = es_warning;\n\n  if (is_cint_kind(float_kind)) {\n    a_constant_ptr whole = local_constant();\n" \
   "    clear_constant(whole, (a_constant_repr_kind)ck_integer);\n    nfcxx_cint_constant(float_kind, float_value, whole);\n" \
   "    result_value = whole->variant.integer_value;\n    release_local_constant(&whole);\n" \
   "    trunc_and_set_integer(&result_value, new_constant, FALSE, FALSE, err_code, err_severity);\n    *depends_on_fp_mode = FALSE;\n    return;\n  }\n" \
   "  is_signed = int_constant_is_signed(new_constant);\n", 1],
  ["  check_assertion(is_complex_type(constant->type) &&\n                  is_real_floating_type(result->type));\n  get_complex_val(constant, &cx);\n",
   "  get_complex_val(constant, &cx);\n  if (is_cint_kind(skip_typerefs(constant->type)->variant.float_kind)) {\n" \
   "    nfcxx_cint_constant(skip_typerefs(constant->type)->variant.float_kind, op == (an_expr_operator_kind)eok_real_part ? &cx.real : &cx.imag,\n" \
   "                        result);\n    return;\n  }\n" \
   "  check_assertion(is_complex_type(constant->type) &&\n                  is_real_floating_type(result->type));\n", 1],
  ["  set_constant_kind(result, (a_constant_repr_kind)ck_complex);\n#if 0\n  /* This is an oversimplified algorithm that can exhibit dynamic range\n",
   "  set_constant_kind(result, (a_constant_repr_kind)ck_complex);\n  if (is_cint_kind(float_kind)) {\n    *depends_on_fp_mode = FALSE;\n" \
   "    if (!nfcxx_cint_divide(float_kind, &cx1, &cx2, result->variant.complex_value)) {\n      *err_code = ec_divide_by_zero;\n" \
   "      *err_severity = es_error;\n    }\n    return;\n  }\n#if 0\n  /* This is an oversimplified algorithm that can exhibit dynamic range\n", 1]])
edit.call("interpret.c", [
  # (an internal variable numbered in order had no symbol that a mangled name could be made of, and equal ones were not one object)
  ["static a_constant_ptr make_object_reflection_variable(\n                                              a_type_ptr         obj_type,\n                                              a_constant_ptr     init_cp,\n                                              a_const_char       *name_prefix,\n                                              a_source_position  *pos)\n",
   "a_variable_ptr nfcxx_object_for_value(a_type_ptr type, a_constant_ptr cp, a_source_position *pos);\n" \
   "static a_boolean nfcxx_has_reflection(a_type_ptr type)\n{\n  a_field_ptr f;\n  type = skip_typerefs(type);\n" \
   "  if (is_array_type(type)) return nfcxx_has_reflection(underlying_array_element_type(type));\n" \
   "  if (is_pointer_type(type) || is_any_reference_type(type)) return nfcxx_has_reflection(type_pointed_to(type));\n" \
   "  if (is_reflection_type(type)) return TRUE;\n" \
   "  if (!is_class_struct_union_type(type)) return FALSE;\n" \
   "  for (f = type->variant.class_struct_union.field_list; f != NULL; f = f->next) {\n" \
   "    a_type_ptr ft = skip_typerefs(f->type);\n" \
   "    /* (a class behind a pointer is not looked into: it can be this one) */\n" \
   "    if (is_pointer_type(ft) || is_any_reference_type(ft)) ft = skip_typerefs(type_pointed_to(ft));\n" \
   "    else if (nfcxx_has_reflection(ft)) return TRUE;\n" \
   "    if (is_reflection_type(ft)) return TRUE;\n  }  /* for */\n  return FALSE;\n}\n\n" \
   "static a_constant_ptr make_object_reflection_variable(\n                                              a_type_ptr         obj_type,\n                                              a_constant_ptr     init_cp,\n                                              a_const_char       *name_prefix,\n                                              a_source_position  *pos)\n", 1],
  ["  a_variable_ptr      vp = make_variable(obj_type, sc_static, NO_SCOPE_DEPTH);\n  a_constant_ptr      result_cp;\n  a_symbol_ptr        sym;\n  a_symbol_locator    loc;\n\n" \
   "  add_temporary_to_front_of_variables_list(\n                                    vp, curr_translation_unit->primary_scope);\n  vp->init_kind = initk_static;\n  vp->initializer.constant = init_cp;\n  vp->is_constexpr = TRUE;\n" \
   "  Small_string<100> name(name_prefix, ++n_object_reflection_variables);\n  clear_locator(&loc, pos);\n  (void)find_symbol(name.as_temp_characters(), name.length(), &loc);\n  sym = make_symbol(sk_variable, &loc);\n  sym->variant.variable.ptr = vp;\n  set_source_corresp(&vp->source_corresp, sym);\n",
   "  a_variable_ptr      vp;\n  a_constant_ptr      result_cp;\n  a_symbol_ptr        sym;\n  a_symbol_locator    loc;\n\n" \
   "  set_type_size(obj_type);\n  if (!nfcxx_has_reflection(obj_type)) {\n    vp = nfcxx_object_for_value(obj_type, init_cp, pos);\n    goto have_variable;\n  }  /* if */\n" \
   "  /* Of reflections, which exist in constant evaluation alone and need not have a mangled name. */\n" \
   "  vp = make_variable(obj_type, sc_static, NO_SCOPE_DEPTH);\n" \
   "  add_temporary_to_front_of_variables_list(\n                                    vp, curr_translation_unit->primary_scope);\n  vp->init_kind = initk_static;\n  vp->initializer.constant = init_cp;\n  vp->is_constexpr = TRUE;\n" \
   "  { Small_string<100> name(name_prefix, ++n_object_reflection_variables);\n    clear_locator(&loc, pos);\n    (void)find_symbol(name.as_temp_characters(), name.length(), &loc);\n  }\n  sym = make_symbol(sk_variable, &loc);\n  sym->variant.variable.ptr = vp;\n  set_source_corresp(&vp->source_corresp, sym);\n" \
   "have_variable:\n", 1],
  [%(#include "templates.h"\n), %(#include "templates.h"\n#{cint}), 1],
  # constant evaluation: a complex value keeps its parts as nfcxx_cint.h does, an integer is an an_integer_value
  *%w[real imag].flat_map do |x|
    [["                *fp_value(result_storage) = cx_value_at(opnd1_value)->#{x};\n",
      "                if (!nfcxx_cint_int_part(opnd1_type, &cx_value_at(opnd1_value)->#{x}, result_storage))\n" \
      "                *fp_value(result_storage) = cx_value_at(opnd1_value)->#{x};\n", 1],
     ["              *fp_value(result_storage) = cx_value(opnd1_value)->#{x};\n",
      "              if (!nfcxx_cint_int_part(opnd1_type, &cx_value(opnd1_value)->#{x}, result_storage))\n" \
      "              *fp_value(result_storage) = cx_value(opnd1_value)->#{x};\n", 1],
     # not `__real x = 1`: the part is no an_integer_value
     ["                *dst = *src;\n                dst->address =\n                   (a_byte*)&((an_internal_complex_value*)dst->address)->#{x};\n",
      "                *dst = *src;\n                if (type_is(opnd1_type, tk_complex) && is_cint_kind(opnd1_type->variant.float_kind)) {\n" \
      "                  do_constexpr_fail(result);\n                  info_with_pos_type(ec_constexpr_type_invalid, &expr->position, opnd1_type, ips);\n" \
      "                }\n                dst->address =\n                   (a_byte*)&((an_internal_complex_value*)dst->address)->#{x};\n", 1]]
  end,
  ["            } else if (type_is(tp, tk_integer) && clang_mode &&\n                       type_is(opnd1_type, tk_complex)) {\n",
   "            } else if (type_is(opnd1_type, tk_complex) && type_is(tp, tk_integer) &&\n" \
   "                       nfcxx_cint_int_part(opnd1_type, &cx_value(opnd1_value)->real, result_storage)) {\n" \
   "              an_error_code ci_code;\n              an_error_severity ci_severity;\n              a_constant_ptr ci_to = local_constant();\n" \
   "              clear_constant(ci_to, (a_constant_repr_kind)ck_integer);\n              ci_to->type = tp;\n" \
   "              trunc_and_set_integer((an_integer_value*)result_storage, ci_to, FALSE, FALSE, &ci_code, &ci_severity);\n" \
   "              *(an_integer_value*)result_storage = ci_to->variant.integer_value;\n              release_local_constant(&ci_to);\n" \
   "            } else if (type_is(tp, tk_integer) && clang_mode &&\n                       type_is(opnd1_type, tk_complex)) {\n", 1],
  ["            } else if (type_is(tp, tk_complex) && clang_mode &&\n",
   "            } else if (type_is(tp, tk_complex) && (clang_mode || is_cint_kind(tp->variant.float_kind)) &&\n", 1],
  ["            if (!extract_value_from_constant(ips, elem_con, elem_addr)) {\n              do_constexpr_fail(result);\n",
   "            if (is_cint_kind(tp->variant.float_kind) && constant_is(elem_con, ck_integer)) {\n" \
   "              *fp_value(elem_addr.address) = nfcxx_cint_part(elem_con);\n            } else\n" \
   "            if (is_cint_kind(tp->variant.float_kind) || !extract_value_from_constant(ips, elem_con, elem_addr)) {\n              do_constexpr_fail(result);\n", 1],
  # `complex float += complex double`: the operation is in the operand's kind, which was taken for the result's
  [/^ +cx_(add|subtract|multiply|divide)\(tp->variant\.float_kind, dst_val,\n +cx_value\(opnd2_value\), dst_val, &err,\n +&depends_on_fp_mode\);\n/,
   ->(m) { "                  if (!type_is(opnd2_type, tk_complex)) {\n                    do_constexpr_fail(result);\n" \
           "                    info_with_pos_type2(ec_constexpr_invalid_type_conversion, &expr->position, opnd2_type, tp, ips);\n                    break;\n                  }\n" \
           "                  nfcxx_cx_assign(cx_#{m[1]}, tp->variant.float_kind, opnd2_type->variant.float_kind, dst_val,\n" \
           "                                  cx_value(opnd2_value), &err, &depends_on_fp_mode);\n" }, 4],
  # ~x had no real part
  ["              fp_negate(opnd1_type->variant.float_kind,\n                        &cx_value(opnd1_value)->imag,\n",
   "              cx_value(result_storage)->real = cx_value(opnd1_value)->real;\n" \
   "              fp_negate(opnd1_type->variant.float_kind,\n                        &cx_value(opnd1_value)->imag,\n", 1]])
edit.call("exprutil.c", [
  # and so are `v && w` and `v || w`, where one is of a class
  ["  if (curr_expr_kind_is_const()) {\n    do_constant_generic_operand_transformations(operand_1);\n    do_constant_generic_operand_transformations(operand_2);\n    known_not_overloaded = TRUE;\n",
   "  a_boolean  nfcxx_class_op = (op == (an_expr_operator_kind)eok_land || op == (an_expr_operator_kind)eok_lor) && constexpr_enabled &&\n" \
   "                              !curr_expr_kind_is(ek_template_arg) &&\n" \
   "                              (is_class_struct_union_type(operand_1->type) || is_template_param_type(operand_1->type) ||\n" \
   "                               is_class_struct_union_type(operand_2->type) || is_template_param_type(operand_2->type));\n" \
   "  if (curr_expr_kind_is_const()) {\n    do_constant_generic_operand_transformations(operand_1);\n    do_constant_generic_operand_transformations(operand_2);\n    known_not_overloaded = !nfcxx_class_op;\n", 1],
  # `!v` of a dependent class value in a constant expression may be its operator!: `static_assert((!v).mask() == 2)` in a template was an
  # error, as the type was taken for bool.
  ["  if (curr_expr_kind_is_const()) {\n    if (address_of_case) {\n      /* For address-of in a constant expression, the operand is an lvalue. */\n",
   "  a_boolean  nfcxx_class_not = op == (an_expr_operator_kind)eok_not && constexpr_enabled && !curr_expr_kind_is(ek_template_arg) &&\n" \
   "                               (is_class_struct_union_type(operand->type) || is_template_param_type(operand->type));\n" \
   "  if (curr_expr_kind_is_const()) {\n    if (address_of_case) {\n      /* For address-of in a constant expression, the operand is an lvalue. */\n", 1],
  ["      do_constant_generic_operand_transformations(operand);\n    }  /* if */\n    known_not_overloaded = TRUE;\n  } else {\n    /* The current expression is not a constant expression. */\n    if (!is_overloadable_type_operand_full(operand, /*first_operand=*/TRUE,\n",
   "      do_constant_generic_operand_transformations(operand);\n    }  /* if */\n    known_not_overloaded = !nfcxx_class_not;\n  } else {\n    /* The current expression is not a constant expression. */\n    if (!is_overloadable_type_operand_full(operand, /*first_operand=*/TRUE,\n", 1],
  # the static objects of std::define_static_string/array/object: one unnamed inline object per value, as a template parameter object is (interpret.c below)
  ["void make_template_param_object_variable_operand(a_variable_ptr  vp,\n",
   "a_variable_ptr nfcxx_object_for_value(a_type_ptr type, a_constant_ptr cp, a_source_position *pos)\n{\n" \
   "  a_constant_handle ch;\n  a_variable_ptr vp;\n  cp->type = type;\n  ch.ptr = cp;\n  vp = template_param_objects->get(ch);\n" \
   "  if (vp == NULL) {\n    a_symbol_ptr sym = make_template_param_object_sym(pos);\n" \
   "    vp = make_variable(type, sc_unspecified, DEPTH_OF_FILE_SCOPE);\n    vp->is_template_param_object = TRUE;\n    vp->is_constexpr = TRUE;\n" \
   "    vp->init_kind = initk_static;\n    vp->initializer.constant = cp;\n    mark_inline_variable(vp, /*is_definition=*/TRUE);\n" \
   "    set_source_corresp(&vp->source_corresp, sym);\n    template_param_objects->map(ch, vp);\n    sym->variant.variable.ptr = vp;\n  }  /* if */\n" \
   "  set_instance_required(symbol_for(vp), TRUE, SIR_NONE);\n  return vp;\n}\n\n" \
   "void make_template_param_object_variable_operand(a_variable_ptr  vp,\n", 1],
  [%(#include "sys_predef.h"\n), %(#include "sys_predef.h"\n#{cint}), 1],
  ["  flt_type_size[(int)fk_last]         = 0;\n",
   "  flt_type_size[(int)fk_last]         = 0;\n  for (int ci = (int)fk_ci_first; ci < (int)fk_last; ++ci) flt_type_size[ci] = nfcxx_cint_size(ci);\n", 1],
  ["    result_fkind = promoted_float_kind(fkind_1, fkind_2);\n    if (result_fkind != (a_float_kind)fk_last) {\n      /* One of the operands had a (possibly complex)",
   "    if (is_cint_kind(fkind_1)) fkind_1 = (a_float_kind)fk_last;\n    if (is_cint_kind(fkind_2)) fkind_2 = (a_float_kind)fk_last;\n" \
   "    result_fkind = promoted_float_kind(fkind_1, fkind_2);\n" \
   "    if ((result_type = nfcxx_cint_common(type_1, type_2)) != NULL) {\n      /* of integer complex types */\n" \
   "    } else if (result_fkind != (a_float_kind)fk_last) {\n      /* One of the operands had a (possibly complex)", 1]])
edit.call("lexical.c", [
  [%(#include "ms_metadata.h"\n), %(#include "ms_metadata.h"\n#{cint}), 1],
  ["        if (!fetch_pp_tokens) {\n          diagnostic_at_line_pos(es_discretionary_error,\n                                 ec_complex_integral_type, curr_char_loc);\n" \
   "        }  /* if */\n        goto end_float_accum;\n",
   "        kind = k_octal;\n        goto int_imaginary_suffix;\n", 1],
  ["        (ch == 'i' || ch == 'I' || ch == 'j' || ch == 'J') &&\n        !is_id_char[*(curr_char_loc+1)-CHAR_MIN]) {\n",
   "        (ch == 'i' || ch == 'I' || ch == 'j' || ch == 'J') &&\n        nfcxx_cint_suffix(curr_char_loc) != 0) {\n      kind = k_decimal;\n", 1],
  # 4i, 4ui, 0x4i, 4il: the constant without the i, made complex
  [/        char saved_ch;\n        if \(!fetch_pp_tokens\) \{\n          diagnostic_at_line_pos\(es_discretionary_error,\n                                 ec_complex_integral_type, curr_char_loc\);\n.*?curr_char_loc = end_of_curr_token \+ 1;\n(?=        goto done;\n)/m,
   "        char ci_text[8];\n        int ci_len = nfcxx_cint_suffix(curr_char_loc), ci_n = 0;\n        if (ci_len == 0 || ci_len > 7) ci_len = 1;\n" \
   "        memcpy(ci_text, curr_char_loc, (size_t)ci_len);\n" \
   "        for (int ci = 0; ci < ci_len; ++ci)\n          if (strchr(\"iIjJ\", ci_text[ci]) == NULL) ((char *)curr_char_loc)[ci_n++] = ci_text[ci];\n" \
   "        end_of_curr_token = curr_char_loc + ci_n - 1;\n" \
   "        conv_integer_literal(kind == k_hex ? 16 : kind == k_octal ? 8 : kind == k_binary ? 2 : 10, &err_code, &err_pos, FALSE);\n" \
   "        memcpy((char *)curr_char_loc, ci_text, (size_t)ci_len);\n" \
   "        a_type_ptr ci_type = err_code == ec_no_error ? nfcxx_cint_type(const_for_curr_token.type) : NULL;\n" \
   "        if (ci_type == NULL) {\n          if (!fetch_pp_tokens) error_at_line_pos(err_code == ec_no_error ? ec_complex_integral_type : err_code, curr_char_loc);\n" \
   "        } else {\n          an_internal_float_value ci_value;\n" \
   "          { a_constant copy = const_for_curr_token;\n            ci_value = nfcxx_cint_part(&copy);\n          }\n" \
   "          clear_constant(&const_for_curr_token, (a_constant_repr_kind)ck_complex);\n          const_for_curr_token.type = ci_type;\n" \
   "          nfcxx_cint_put(ci_type->variant.float_kind, 0, &const_for_curr_token.variant.complex_value->real);\n" \
   "          const_for_curr_token.variant.complex_value->imag = ci_value;\n        }\n        ctoken = tok_float_constant;\n" \
   "        end_of_curr_token = curr_char_loc + ci_len - 1;\n        curr_char_loc = end_of_curr_token + 1;\n", 1],
  ["  if (possible_start_of_ud_suffix == curr_char_loc) {\n    /* No numeric suffix was seen. */\n",
   "  if (gnu_imaginary_literals_allowed && (ch == 'i' || ch == 'I' || ch == 'j' || ch == 'J') &&\n" \
   "      nfcxx_cint_suffix(possible_start_of_ud_suffix) != 0) {\n    if (prefer_udl_over_imag_suffix) {\n      tentative_udl_lookup = TRUE;\n" \
   "    } else {\n      curr_char_loc = possible_start_of_ud_suffix;\n      goto int_imaginary_suffix;\n    }\n  }\n" \
   "  if (possible_start_of_ud_suffix == curr_char_loc) {\n    /* No numeric suffix was seen. */\n", 1]], patched: true)
edit.call("decl_spec.c", [
  [%(#include "ifc_modules.h"\n), %(#include "ifc_modules.h"\n#{cint}), 1],
  ["    if (complex_attr != cxa_none &&\n        basic_type != bt_float && basic_type != bt_double &&\n",
   "    a_boolean nfcxx_cint_spec = gnu_mode && complex_attr == cxa_complex &&\n" \
   "      (basic_type == bt_char || basic_type == bt_int || (basic_type == bt_none && (sign != sign_none || size != size_none)));\n" \
   "    if (complex_attr != cxa_none && !nfcxx_cint_spec &&\n        basic_type != bt_float && basic_type != bt_double &&\n", 1],
  ["                                   saturating_fixed_point)) {\n        err = TRUE;\n      } else {\n",
   "                                   saturating_fixed_point)) {\n        err = TRUE;\n      } else {\n" \
   "        if (nfcxx_cint_spec && *type_ptr != NULL && !is_error_type(*type_ptr)) {\n          *type_ptr = nfcxx_cint_type(*type_ptr);\n" \
   "          if (*type_ptr == NULL) {\n            pos_error(ec_complex_integral_type, &error_position);\n            *type_ptr = error_type();\n          }\n        }\n", 1]])
edit.call("il_to_str.c", [
  [%(#include "il_walk.h"\n), %(#include "il_walk.h"\n#{cint}), 1],
  [%(    default:              p = "**BAD-FLOAT-KIND**";\n),
   %(    default:              p = is_cint_kind(kind) ? int_kind_name(nfcxx_cint_int(kind)) : "**BAD-FLOAT-KIND**";\n), 1]])
edit.call("lower_name.c", [
  [%(#include "sys_predef.h"\n), %(#include "sys_predef.h"\n#{cint}), 1],
  ["      case tk_complex:\n        switch (type->variant.float_kind) {\n",
   "      case tk_complex:\n        if (is_cint_kind(type->variant.float_kind)) {\n          s = nfcxx_cint_mangled(type->variant.float_kind);\n          break;\n        }\n" \
   "        switch (type->variant.float_kind) {\n", 1],
  [body["static void add_float_value_to_mangled_name"],
   "  if (is_cint_kind(float_kind)) {\n    char digits[32];\n    unsigned long long v = nfcxx_cint_get(value);\n" \
   "    int minus = nfcxx_cint_signed(float_kind) && (long long)v < 0;\n" \
   "    (void)snprintf(digits, sizeof digits, \"%s%llu\", minus ? \"n\" : \"\", minus ? 0 - v : v);\n    add_str_to_mangled_name(digits, mctl);\n    return;\n  }\n", 1],
  ["    check_assertion(con->variant.aggregate.first_constant->kind ==\n                                              (a_constant_repr_kind)ck_float &&\n" \
   "                    con->variant.aggregate.last_constant->kind ==\n                                               (a_constant_repr_kind)ck_float);\n" \
   "    *real = con->variant.aggregate.first_constant->variant.float_value;\n    *imag = con->variant.aggregate.last_constant->variant.float_value;\n",
   "    *real = nfcxx_cint_part(con->variant.aggregate.first_constant);\n    *imag = nfcxx_cint_part(con->variant.aggregate.last_constant);\n", 1]])
# (the length of a literal, for the literals.c edit above: the bytes of a character that is not UTF-8 are all kept)
edit.call("lexical.c", [
  ["        if (err) {\n          /* conv_string_literal will replace an erroneous multibyte\n",
   "        if (err && literal_kind != SCLK_ORDINARY_LITERAL && literal_kind != SCLK_UTF8_LITERAL) {\n" \
   "          /* conv_string_literal will replace an erroneous multibyte\n", 1]], patched: true)
# The memory of a very large unit. A token that comes out of a cache and is saved in another is the same token (be/nfcxx_fetched_token.h)
edit.call("lexical.c", [
  ["a_shared_token a_token_factory::copy_curr_token()\n/*\nConstruct and return a shared token representing the current token.\n*/\n{\n",
   "#include \"nfcxx_fetched_token.h\"\n\na_shared_token a_token_factory::copy_curr_token()\n/*\nConstruct and return a shared token representing the current token.\n*/\n{\n  if (curr_token_is_fetched_token()) return *fetched_token;\n", 1],
  ["  }  /* if */\n  return result;\n}  /* a_token_factory::copy_curr_token */",
   "  }  /* if */\n  *fetched_token = result;\n  return result;\n}  /* a_token_factory::copy_curr_token */", 1],
  # (get_token_from_cached_token_rescan_stack, once it has one that is no flush)
  [%r{cached_token_rescan_stack->pop_back\(\);\n    \}  /\* while \*/\n    check_assertion_str2.*?\n  /\* Entry is for a token \(normal case\)\. \*/\n}m,
   ->(m) { m[0] + "  *detail::fetched_token = token;\n" }, 1],
  ["    /* Remove the first entry from the list. */\n    token = (*(reusable_cache_stack->next_token)).ptr();\n",
   "    /* Remove the first entry from the list. */\n    *detail::fetched_token = *(reusable_cache_stack->next_token);\n    token = detail::fetched_token->ptr();\n", 1],
  ["      pch_saved_var_array_elem(cached_token_rescan_stack),\n",
   "      pch_saved_var_array_elem(cached_token_rescan_stack),\n      pch_saved_var_array_elem(detail::fetched_token),\n", 1],
  ["  avail_scanning_token_caches = new_fe<Dyn_array<a_token_cache*>>(\n",
   "  detail::fetched_token = new_fe<a_shared_token>();\n  avail_scanning_token_caches = new_fe<Dyn_array<a_token_cache*>>(\n", 1]], patched: true)
# (a routine's flag that nothing set to FALSE: whether a constructor that does nothing was called depended on what the memory had been)
edit.call("il_alloc.c", [
  ["  rp->has_no_effect               = FALSE;\n",
   "  rp->has_no_effect               = FALSE;\n  rp->eh_frame_elided             = FALSE;\n", 1]])
# When memory is short, the program's own data goes to a mapped file, which the kernel can write out (be/nfcxx_region_file.h)
edit.call("mem_manage.c", [
  [%(#include "direct_allocator.h"\n), %(#include "direct_allocator.h"\n#include "nfcxx_region_file.h"\n), 1],
  ["  } else {\n    alloc_addr = malloc_with_check(alloc_size);\n  }  /* if */\n",
   "  } else {\n" \
   "    /* (the blocks of ordinary size, which are kept to the end: a larger one can be freed) */\n" \
   "    alloc_addr = alloc_size == HOST_ALLOCATION_INCREMENT ? nfcxx_region_block((int)region_number, alloc_size) : NULL;\n" \
   "    if (alloc_addr != NULL) {\n      in_chunk = TRUE;\n    } else {\n" \
   "      alloc_addr = malloc_with_check(alloc_size);\n    }  /* if */\n  }  /* if */\n", 1],
  ["  a_mem_block_header_ptr prev_hdr_found = NULL;\n\n  db_enter(5, \"alloc_mem_block\");\n",
   "  a_mem_block_header_ptr prev_hdr_found = NULL;\n  a_boolean              in_chunk = FALSE;\n\n  db_enter(5, \"alloc_mem_block\");\n", 1],
  ["  hdr->malloc_size = alloc_size;\n  hdr->start_of_block", "  hdr->malloc_size = in_chunk ? 0 : alloc_size;\n  hdr->start_of_block", 1],
  ["    available_local_constants = NULL;\n  }  /* if */\n  db_exit();\n}  /* free_memory_region */\n",
   "    available_local_constants = NULL;\n  }  /* if */\n" \
   "  if (region_number == FRONT_END_REGION_NUMBER) nfcxx_region_front_end_done();\n  db_exit();\n}  /* free_memory_region */\n", 1]])
# __PRETTY_FUNCTION__ in GCC's words (be/nfcxx_pretty.h): the types, and a parameter pack as `E ...V = {A, B}`
pretty = %(#include "nfcxx_pretty.h"\n)
# (an enum of a class template that is declared and not defined has no enumerators to instantiate: it is an assertion there)
edit.call("templates.c", [
  ["    if (!enum_sym->variant.enumeration.extra_info->instantiated) {\n      instantiate_template_enum(enum_type);\n",
   "    if (!enum_sym->variant.enumeration.extra_info->instantiated &&\n" \
   "        !(nfcxx_enum_undefined(enum_sym->variant.enumeration.extra_info->template_sym))) {\n      instantiate_template_enum(enum_type);\n", 1],
  [/^void instantiate_template_enum_if_needed\(/,
   "static a_boolean nfcxx_enum_undefined(a_symbol_ptr template_sym)\n{\n" \
   "  a_template_cache_ptr cache = template_sym == NULL ? NULL : cache_for_template(template_sym->variant.enumeration.extra_info->template_info);\n" \
   "  return cache == NULL || cache->tokens.is_empty();\n}\n\nvoid instantiate_template_enum_if_needed(", 1]], patched: true)
# A friend template of a class template: its parameters move to the outermost nesting depth after they were scanned, and a type
# that names one of them (typename enable_if<B, int>::type = 0) holds a copy of a non-type parameter at its old depth.
edit.call("templates.c", [
  [%q~static void update_param_depth_and_default_args(
			a_tmpl_decl_state_ptr		decl_state,
			a_template_decl_info_ptr	decl_info,
			a_boolean			update_nesting_depths,
			a_boolean			*is_dependent)
/*~,
   %q~static void nfcxx_move_param_type(a_template_decl_info_ptr decl_info,
                                  int shift, a_source_position *pos,
                                  a_type_ptr *type)
/*
*type names template parameters of decl_info (and of the declarations around it) at the nesting depth they had before it was
lowered by shift: make it name them at their depth now.
*/
{
  if (decl_info->enclosing_template_decl != NULL) {
    nfcxx_move_param_type(decl_info->enclosing_template_decl, shift, pos,
                          type);
  }  /* if */
  if (decl_info->parameters != NULL) {
    a_template_param_ptr  orig_params;
    a_template_arg_ptr    proto_args;
    a_type_ptr            new_type;
    a_ctws_state          ctws_state;
    a_boolean             copy_error = FALSE;
    orig_params = copy_template_param_list_with_new_depth(
                    decl_info->parameters,
                    (a_template_nesting_depth)
                      (nesting_depth_of_template_param(decl_info->parameters) +
                       shift));
    proto_args = create_prototype_arg_list(NULL, decl_info->parameters,
                                           /*add_pack_descr=*/FALSE);
    init_ctws_state(&ctws_state);
    new_type = copy_type_with_substitution(*type, proto_args, orig_params, pos,
                                           (CTWS_ADJUST_COORDINATES |
                                            CTWS_MAY_BE_RESCANNED),
                                           &copy_error, &ctws_state);
    if (!copy_error) *type = new_type;
    free_template_arg_list(proto_args);
  }  /* if */
}  /* nfcxx_move_param_type */


static void update_param_depth_and_default_args(
			a_tmpl_decl_state_ptr		decl_state,
			a_template_decl_info_ptr	decl_info,
			a_boolean			update_nesting_depths,
			a_boolean			*is_dependent)
/*~, 1],
  [%q~  /*coverity[var_deref_model]*/
  complete_template_decl(decl_info->template_decl, decl_info->parameters);
  if (update_nesting_depths && orig_nesting_depth != 0 &&~,
   %q~  if (update_nesting_depths && orig_nesting_depth > decl_state->nesting_depth) {
    for (tpp = templ_params; tpp != NULL; tpp = tpp->next) {
      if (tpp->param_symbol->kind == sk_constant && !tpp->uses_auto &&
          tpp->variant.constant.type_involves_template_param) {
        nfcxx_move_param_type(decl_info,
                              orig_nesting_depth - decl_state->nesting_depth,
                              &tpp->param_symbol->decl_position,
                              &tpp->variant.constant.ptr->type);
      }  /* if */
    }  /* for */
  }  /* if */
  /*coverity[var_deref_model]*/
  complete_template_decl(decl_info->template_decl, decl_info->parameters);
  if (update_nesting_depths && orig_nesting_depth != 0 &&~, 1]], patched: true)
edit.call("overload.c", [
  # f(x) in a template being substituted only in part (explicit arguments), x of a type decltype(e) that is known although e has
  # a parameter in it (range-v3): the argument has that type. A parameter deduced as the decltype would be "dependent" in the
  # default arguments, and enable_if<sizeof(T) > 0> the primary template
  ["static a_boolean deduce_one_parameter(\n",
   %q~static a_type_ptr nfcxx_known_type(a_type_ptr type)
/*
Return type, or the type that it is where it is a decltype of an expression with template parameters in it and a type without.
*/
{
  a_type_ptr  tp = type;

  while (tp->kind == (a_type_kind)tk_typeref) {
    if (tp->variant.typeref.is_dependent_type_operator) {
      if (is_template_dependent_type(tp->variant.typeref.type)) {
        break;
      }  /* if */
      type = make_qualified_type(tp->variant.typeref.type,
                                 get_type_qualifiers(type));
    }  /* if */
    tp = tp->variant.typeref.type;
  }  /* while */
  return type;
}  /* nfcxx_known_type */


static a_boolean deduce_one_parameter(
~, 1],
  ["      arg_type = operand->type;\n", "      arg_type = nfcxx_known_type(operand->type);\n", 1]])
# Static objects of reflection and class values as template arguments have gcc's names. An object first named in a template argument was
# `__V1`, a weak symbol that another unit's first object has too, and the linker made them one.
edit.call("lower_name.c", [
  ["static a_constant_ptr mangled_braced_expression(a_constant_ptr           con,\n                                                a_mangling_control_block *mctl)\n/*\nDesignated",
   %q~/* nfcxx: a variable of a function as a template argument (`template <int *P> ...` with a static variable) has the function in its name:
   the same names in two functions, or in two instances of a template, are two arguments */
static a_boolean nfcxx_local_static(a_variable_ptr variable)
{
  a_source_correspondence *scp = &variable->source_corresp;
  a_symbol_ptr            sym = (a_symbol_ptr)scp->assoc_info;
  return scp->enclosing_routine != NULL && !scp->is_class_member && variable->storage_class != (a_storage_class)sc_extern &&
         sym != NULL && sym->kind == (a_symbol_kind)sk_variable && has_name(variable) &&
         (scp->is_local_to_function || sym->variant.variable.ptr->promoted_local_static);
}

static void nfcxx_mangled_local_static(a_variable_ptr variable, a_mangling_control_block *mctl)
{
  add_prefix_for_local_entity(variable->source_corresp.enclosing_routine, mctl);
  mangled_name_with_length(unmangled_or_fabricated_name_of(&variable->source_corresp), mctl);
  add_discriminator_if_necessary(&variable->source_corresp, mctl);
}

/* nfcxx: the names of class values as template arguments, as gcc has them */

/* Is an element all zero? An element of a union that is named is one, whatever it holds. */
static a_boolean nfcxx_zero_element(a_constant_ptr cp)
{
  a_constant_ptr ep;
  switch (cp->kind) {
    case ck_integer:
      return cmplit_integer_constant(cp, (a_host_large_integer)0) == 0;
    case ck_float: {
      a_float_kind fk = skip_typerefs(cp->type)->variant.float_kind;
      return fp_is_zero_constant(fk, &cp->variant.float_value) && !fp_signbit(fk, &cp->variant.float_value);
    }
    case ck_ptr_to_member:
      return pm_constant_is_null(cp);
    case ck_init_repeat:
      return nfcxx_zero_element(cp->variant.init_repeat.constant);
    case ck_designator:
      return !cp->variant.designator.is_field_designator;
    case ck_aggregate:
      for (ep = cp->variant.aggregate.first_constant; ep != NULL; ep = ep->next) {
        if (!nfcxx_zero_element(ep)) return FALSE;
      }
      return TRUE;
    default:
      return FALSE;
  }
}

static a_constant_ptr mangled_braced_expression(a_constant_ptr con, a_mangling_control_block *mctl);

/* The elements up to the last that is not zero. A character of an array of bytes is unsigned and has the array's `const`. */
static void nfcxx_mangled_value_list(a_constant_ptr con, a_mangling_control_block *mctl)
{
  a_type_ptr      type = skip_typerefs(con->type), etype = NULL;
  a_constant_ptr  cp, last = NULL;
  a_boolean       done = FALSE, bytes = FALSE;

  for (cp = con->variant.aggregate.first_constant; cp != NULL; cp = cp->next) {
    if (!nfcxx_zero_element(cp)) last = cp;
  }
  if (last == NULL) return;
  if (type->kind == (a_type_kind)tk_array) {
    a_type_ptr u;
    etype = type->variant.array.element_type;
    u = skip_typerefs(etype);
    if (u->kind == (a_type_kind)tk_integer && !u->variant.integer.enum_type && !is_bool_type(u)) {
      bytes = u->size == 1;
      if (!bytes && !(nfcxx_text_object && (u->variant.integer.wchar_t_type || u->variant.integer.char16_t_type ||
                                            u->variant.integer.char32_t_type))) etype = NULL;
    } else {
      etype = NULL;
    }
  } else if (type->kind == (a_type_kind)tk_union && con->variant.aggregate.first_constant->kind != (a_constant_repr_kind)ck_designator) {
    a_field_ptr field = type->variant.class_struct_union.field_list;
    while (field != NULL && field->is_bit_field && field->source_corresp.name == NULL) field = field->next;
    if (field != NULL && field->source_corresp.name != NULL) {
      add_str_to_mangled_name("di", mctl);
      mangled_name_with_length(unmangled_name_of(&field->source_corresp), mctl);
    }
  }
  for (cp = con->variant.aggregate.first_constant; cp != NULL && !done;) {
    done = cp == last || (cp->kind == (a_constant_repr_kind)ck_designator && cp->next == last);
    if (etype != NULL && (cp->kind == (a_constant_repr_kind)ck_integer ||
                          (cp->kind == (a_constant_repr_kind)ck_init_repeat &&
                           cp->variant.init_repeat.constant->kind == (a_constant_repr_kind)ck_integer))) {
      a_boolean       repeat = cp->kind == (a_constant_repr_kind)ck_init_repeat;
      a_constant_ptr  ip = repeat ? cp->variant.init_repeat.constant : cp;
      a_targ_size_t   n = repeat ? cp->variant.init_repeat.count : 1;
      for (; n > 0; n--) {
        a_number_buffer value = decimal_str_for_integer_constant(ip);
        if (!bytes) {   /* gcc writes the bytes of a wide string, up to the last that is not zero */
          unsigned long v = strtoul(value.as_temp_characters(), NULL, 10);
          int k, size = (int)skip_typerefs(etype)->size;
          for (k = 0; k < size && !(done && n == 1 && v == 0); k++, v >>= 8) {
            add_to_mangled_name('L', mctl);
            mangled_encoding_for_type(etype, mctl);
            add_number_to_mangled_name(v & 0xff, mctl);
            add_to_mangled_name('E', mctl);
          }
          continue;
        }
        add_to_mangled_name('L', mctl);
        mangled_encoding_for_type(etype, mctl);
        if (value[0] == '-') {
          add_number_to_mangled_name((unsigned long)(256 - atol(value.as_temp_characters() + 1)), mctl);
        } else {
          add_str_to_mangled_name(value.as_temp_characters(), mctl);
        }
        add_to_mangled_name('E', mctl);
      }
      cp = cp->next;
    } else {
      cp = mangled_braced_expression(cp, mctl);
    }
  }
}

/* A static object as a template argument: gcc writes its whole symbol like an identifier, with its length. That symbol is made
   with substitutions of its own, so the ones of the name around it are put aside. */
static void nfcxx_mangled_static_object(a_variable_ptr variable, a_mangling_control_block *mctl)
{
  a_substitution_ptr  sp;
  a_boolean           saved_list = nfcxx_value_list, saved_text = nfcxx_text_object;
  char                *name;

  for (sp = mctl->first_substitution; sp != NULL; sp = sp->next) {
    substitution_cache[subst_hash(sp->entity)] = NULL;
    ((a_source_correspondence*)sp->entity)->on_mangling_substitution_list = FALSE;
  }
  nfcxx_value_list = nfcxx_text_object = FALSE;
  name = strdup(get_mangled_variable_name(variable));
  nfcxx_value_list = saved_list;
  nfcxx_text_object = saved_text;
  for (sp = mctl->first_substitution; sp != NULL; sp = sp->next) {
    a_substitution_ptr *head = &substitution_cache[subst_hash(sp->entity)];
    sp->next_bucket = *head;
    *head = sp;
    ((a_source_correspondence*)sp->entity)->on_mangling_substitution_list = TRUE;
  }
  if (name != NULL) mangled_name_with_length(name, mctl);
  free(name);
}


~ +
   "static a_constant_ptr mangled_braced_expression(a_constant_ptr           con,\n                                                a_mangling_control_block *mctl)\n/*\nDesignated", 1],
  ["static void mangled_name_with_length(a_const_char             *name,\n                                     a_mangling_control_block *mctl);\n",
   "static void mangled_name_with_length(a_const_char             *name,\n                                     a_mangling_control_block *mctl);\n" \
   "/* nfcxx_value_list: the list being written is of a class value (not a compound literal of an expression in a signature);\n" \
   "   nfcxx_text_object: of a static object that is a string */\n" \
   "STATIC_THREAD a_boolean nfcxx_value_list = FALSE, nfcxx_text_object = FALSE;\n" \
   "static void nfcxx_mangled_static_object(a_variable_ptr variable, a_mangling_control_block *mctl);\n" \
   "static a_boolean nfcxx_local_static(a_variable_ptr variable);\n" \
   "static void nfcxx_mangled_local_static(a_variable_ptr variable, a_mangling_control_block *mctl);\n" \
   "static void add_discriminator_if_necessary(a_source_correspondence *scp, a_mangling_control_block *mctl);\n" \
   "static void nfcxx_mangled_value_list(a_constant_ptr con, a_mangling_control_block *mctl);\n", 1],
  ["  if (!has_name(variable) &&\n      !struct_binding_container_needs_mangling(variable)) {\n    /* An anonymous union can",
   "  if (!has_name(variable) && !variable->is_template_param_object &&\n      !struct_binding_container_needs_mangling(variable)) {\n    /* An anonymous union can", 1],
  ["  if (!suppress_address_of && !is_any_reference_type(con->type)) {\n", "  if (!suppress_address_of && (nfcxx_value_list || !is_any_reference_type(con->type))) {\n", 1],
  ["    if (is_pointer_type(con->type)) {\n      /* Add an initial \"address of\" mangling. */\n",
   "    if (nfcxx_value_list || is_pointer_type(con->type)) {\n      /* Add an initial \"address of\" mangling. */\n", 1],
  ["    /* Give a variable proper mangling (earlier versions mangled just the\n       name, which is incomplete).  The earlier code is maintained for\n       backward compatibility. */\n" \
   "    mangled_variable_name_with_possible_qualification(variable, mctl);\n",
   "    if (variable->is_template_param_object) nfcxx_mangled_static_object(variable, mctl);\n" \
   "    else if (nfcxx_local_static(variable)) nfcxx_mangled_local_static(variable, mctl);\n" \
   "    else mangled_variable_name_with_possible_qualification(variable, mctl);\n", 1],
  ["    add_str_to_mangled_name(\"tl\", mctl);\n    mangled_encoding_for_type(type, mctl);\n",
   "    a_boolean value_list = nfcxx_value_list;\n    add_str_to_mangled_name(\"tl\", mctl);\n" \
   "    nfcxx_value_list = FALSE;\n    mangled_encoding_for_type(type, mctl);\n    nfcxx_value_list = value_list;\n", 1],
  ["    if (con->kind == (a_constant_repr_kind)ck_aggregate) {\n      /* Mangle a list of constants in the aggregate. */\n",
   "    if (con->kind == (a_constant_repr_kind)ck_aggregate && nfcxx_value_list) {\n      nfcxx_mangled_value_list(con, mctl);\n" \
   "    } else if (con->kind == (a_constant_repr_kind)ck_aggregate) {\n      /* Mangle a list of constants in the aggregate. */\n", 1],
  ["        mangled_braced_init_list((an_expr_node_ptr)NULL, con, con->type, mctl);\n",
   "        a_boolean value_list = nfcxx_value_list;\n        if (!in_dependent_expr) nfcxx_value_list = TRUE;\n" \
   "        mangled_braced_init_list((an_expr_node_ptr)NULL, con, con->type, mctl);\n        nfcxx_value_list = value_list;\n", 1],
  ["    mangled_encoding_for_constant(((a_variable_ptr)scp)->initializer.constant,\n                                  /*old_form=*/FALSE,\n                                  /*in_dependent_expr=*/FALSE,\n" \
   "                                  /*suppress_address_of=*/FALSE,\n                                  mctl);\n    add_to_mangled_name('E', mctl);\n  } else {\n    /* Output the name of the member/variable. */\n",
   "    nfcxx_text_object = is_array_type(((a_variable_ptr)scp)->type);\n" \
   "    mangled_encoding_for_constant(((a_variable_ptr)scp)->initializer.constant,\n                                  /*old_form=*/FALSE,\n                                  /*in_dependent_expr=*/FALSE,\n" \
   "                                  /*suppress_address_of=*/FALSE,\n                                  mctl);\n    nfcxx_text_object = FALSE;\n    add_to_mangled_name('E', mctl);\n  } else {\n    /* Output the name of the member/variable. */\n", 1]], patched: true)
edit.call("interpret.c", [
  # std::define_static_string took what is before the first null character: only the one that ends a string literal is dropped
  ["  a_boolean       stop_at_null;\n", "  a_targ_size_t   nfcxx_end;\n  a_boolean       stop_at_null;\n", 1],
  ["    if (builder->stop_at_null && is_zero_constant(con)) {\n",
   "    if (builder->stop_at_null && builder->count + 1 == builder->nfcxx_end && is_zero_constant(con)) {\n", 1],
  ["    builder.stop_at_null = is_string;\n",
   "    builder.stop_at_null = is_string;\n" \
   "    builder.nfcxx_end = plan == NULL ? range_type->variant.array.variant.number_of_elements : 0;\n", 1]], patched: true)
# Identifiers are kept in UTF-8, which is what gcc's symbols have: `größe` was gr_u00f6_u00dfe, and 15 long in a mangled name
edit.call("host_envir.h", [
  ["#define IDENTIFIER_STRINGS_ALLOW_MULTIBYTE_CHARS FALSE\n", "#define IDENTIFIER_STRINGS_ALLOW_MULTIBYTE_CHARS TRUE\n", 1]])
# __builtin_huge_val, nan, nans and inf of _Float16, bfloat16, _Float32, _Float32x, _Float64 and _Float128 (<limits>) are folded as those of
# float and double are: a call was left, of a function that no library has, and it was no constant expression
edit.call("folding.c", [
  ["      case bfk_huge_vall:\n", "      case bfk_huge_vall:\n      case bfk_huge_valf16:\n      case bfk_huge_valf32:\n      case bfk_huge_valf32x:\n      case bfk_huge_valf64:\n      case bfk_huge_valf128:\n", 2],
  ["      case bfk_nansl:\n", "      case bfk_nansl:\n      case bfk_nansf16:\n      case bfk_nansf16b:\n      case bfk_nansf32:\n      case bfk_nansf32x:\n      case bfk_nansf64:\n      case bfk_nansf128:\n", 2],
  ["      case bfk_nanl:\n", "      case bfk_nanl:\n      case bfk_nanf16:\n      case bfk_nanf32:\n      case bfk_nanf32x:\n      case bfk_nanf64:\n      case bfk_nanf128:\n", 2],
  ["      case bfk_infl:\n", "      case bfk_infl:\n      case bfk_inff16:\n      case bfk_inff32:\n      case bfk_inff32x:\n      case bfk_inff64:\n      case bfk_inff128:\n", 2],
  ["                kind == (a_builtin_function_kind)bfk_nansl) {\n",
   "                kind == (a_builtin_function_kind)bfk_nansl ||\n                kind == (a_builtin_function_kind)bfk_nansf16 ||\n                kind == (a_builtin_function_kind)bfk_nansf16b ||\n                kind == (a_builtin_function_kind)bfk_nansf32 ||\n                kind == (a_builtin_function_kind)bfk_nansf32x ||\n                kind == (a_builtin_function_kind)bfk_nansf64 ||\n                kind == (a_builtin_function_kind)bfk_nansf128) {\n", 1]], patched: true)
# The name of an unnamed namespace, in a file that defines no external name: made of the file's time and the working directory, which
# are one for all files of a Nix build. a/x.cc and b/x.cc had one name then, and the linker took the instances of a template
# for a type of one for those of the other. The path of the file is in it too.
edit.call("host_envir.c", [
  ["        if (len2 != 0) {\n          crc = crc_32(str2, crc);\n        }  /* if */\n",
   "        if (len2 != 0) {\n          crc = crc_32(str2, crc);\n          crc = crc_32(file_name, crc);\n        }  /* if */\n", 1]])
# The -m options of the unit, for the vector helpers it calls (be/nfcxx_ir.c, ir_vh_unit_target)
edit.call("fe_wrapup.c", [
  ["#include \"pch.h\"\n", "#include \"pch.h\"\n#define NFCXX_OMP_WRAPUP 1\n#{inc}", 1],
  ["  if (list_macro_definitions) {\n", "  nfcxx_omp_find_isas();\n  if (list_macro_definitions) {\n", 1]])
edit.call("class_decl.c", [
  # The defaults of an inherited constructor are copied when its class's fixups run, or early for an overload set in a class
  # that is still open. The constructor that it is copied from can be inherited too, and wait for its own copy
  # (range-v3: mixin<B> : B, with B::B from basic_mixin, inside another class)
  ["  check_assertion(brp != NULL);\n  if (is_copy_or_move_ctor) {\n    /* Copy/move constructors can only be inherited",
   "  check_assertion(brp != NULL);\n" \
   "  if (brp->is_inheriting_ctor) {\n" \
   "    a_type_ptr  parent = parent_class_of(brp);\n" \
   "    if (class_symbol_supp(symbol_for(parent))->routine_fixup_list != NULL) {\n" \
   "      a_type_qualifier_set  *p_quals = NULL;\n" \
   "      push_class_and_template_reactivation_scope(\n" \
   "                               parent, is_unspecialized_template_class(parent),\n" \
   "                               /*extend_namespace=*/TRUE);\n" \
   "      copy_inh_ctor_default_args_if_needed(brp,\n" \
   "                                           is_copy_constructor(\n" \
   "                                             brp, parent, p_quals,\n" \
   "                                             /*include_move_ctors=*/TRUE,\n" \
   "                                             /*is_declarative_context=*/TRUE));\n" \
   "      pop_class_reactivation_scope();\n" \
   "    }  /* if */\n" \
   "  }  /* if */\n" \
   "  if (is_copy_or_move_ctor) {\n    /* Copy/move constructors can only be inherited", 1]], patched: true)
edit.call("scope_stk.c", [
  # The body of a generic lambda in a block with `using namespace r;`, instantiated from a template of r: the block was entered
  # again with r's scope before it, and only then set to follow the file's. A namespace in r that is visible with r (unnamed,
  # inline) stayed attached to r's scope, which the lookup does not pass (range-v3's `next` in a lambda given to split_when)
  ["      if (set_value) {\n        new_depth = audp->scope_depth_at_which_using_directive_applies;\n",
   "      if (set_value) {\n        new_depth = determine_scope_at_which_using_directive_applies(\n" \
   "                                                          nssp->symbol, ssep);\n" \
   "        audp->scope_depth_at_which_using_directive_applies = new_depth;\n", 1]], patched: true)
edit.call("il_to_str.c", [
  [/^void form_a_template_arg\(/, "#{pretty}extern \"C\" { int nfcxx_gcc_text; }\n\
static a_boolean is_enum_constant_equivalent(a_constant_ptr constant, a_constant_ptr *equiv_constant);\n\
/* A template argument of enum type that is the value of an enumerator, however it was computed (a cast, an alias, E{}), is its name. */\n\
static a_boolean nfcxx_gcc_enumerator(a_constant_ptr con, an_il_to_str_output_control_block_ptr octl)\n\
{\n\
  a_constant_ptr name = NULL;\n\
  if (!nfcxx_gcc_text || con->kind != (a_constant_repr_kind)ck_integer || !is_enum_type(con->type)) return FALSE;\n\
  if (!is_enum_constant_equivalent(con, &name)) return FALSE;\n\
  form_name(&name->source_corresp, iek_constant, octl);\n\
  return TRUE;\n\
}\n\nvoid form_a_template_arg(", 1],
  ["            form_constant(con, need_parens, octl);\n            con->implicit_cast = saved_implicit_cast;\n",
   "            if (!nfcxx_gcc_enumerator(con, octl)) form_constant(con, need_parens, octl);\n            con->implicit_cast = saved_implicit_cast;\n", 1],
  ["    default:                    p = \"**BAD-INT-KIND**\";\n  }  /* switch */\n",
   "    default:                    p = \"**BAD-INT-KIND**\";\n  }  /* switch */\n  if (nfcxx_gcc_text) p = nfcxx_gcc_int_name(p);\n", 1],
  ["  if (esp == NULL || esp->throw_any || esp->indeterminate) {\n    /* Nothing to output. */\n",
   "  if (esp == NULL || esp->throw_any || esp->indeterminate || nfcxx_gcc_text) {\n    /* Nothing to output. */\n", 1],
  ["  if (!octl->part_of_ud_literal) {\n    /* Put out a suffix if needed.", "  if (!octl->part_of_ud_literal && !nfcxx_gcc_text) {\n    /* Put out a suffix if needed.", 1],
  ["    }  /* if */\n    octl->output_str(\">\", octl);\n    if (octl->gen_compilable_code) {\n",
   "    }  /* if */\n    if (nfcxx_gcc_text && pos_in_temp_text_buffer > 0 && temp_text_buffer[pos_in_temp_text_buffer - 1] == '>') octl->output_str(\" \", octl);\n" \
   "    octl->output_str(\">\", octl);\n    if (octl->gen_compilable_code) {\n", 1],
  ["    is_negative = TRUE;\n    output_optional_open_paren(&need_parens, &need_negative_close_paren, octl);\n",
   "    is_negative = TRUE;\n    if (!nfcxx_gcc_text) output_optional_open_paren(&need_parens, &need_negative_close_paren, octl);\n", 1],
  ["  if (tap->is_pack || tap->has_pack_ellipsis) octl->output_str", "  if (!nfcxx_gcc_text && (tap->is_pack || tap->has_pack_ellipsis)) octl->output_str", 1]], patched: true)
# `#pragma GCC target` around a function template, or a member template: a target attribute of it, as of an ordinary function, so of its instances
pragma_target = "if (gcc_pragma_options_stack != NULL) attach_target_pragma_attribute(&dps->prefix_attributes);\n"
edit.call("decls.c", [["  attach_decl_attributes(dps, func_info->is_definition);\n", "  #{pragma_target}  attach_decl_attributes(dps, func_info->is_definition);\n", 1]],
          patched: true)
edit.call("class_decl.c", [["    attach_decl_attributes(dps, (a_boolean)func_info->is_definition);\n",
                            "    #{pragma_target}    attach_decl_attributes(dps, (a_boolean)func_info->is_definition);\n", 1]], patched: true)
# -fno-rtti: a virtual function table has a null pointer to its type information, as gcc's (a class that is thrown keeps its own)
edit.call("lower_il.c", [["#if ABI_CHANGES_FOR_RTTI\n      if (generate_rtti_typeinfo) {\n        /* A pointer to a typeinfo variable is put",
                          "#if ABI_CHANGES_FOR_RTTI\n      if (rtti_enabled) {\n        /* A pointer to a typeinfo variable is put", 1]], patched: true)
# std::meta::identifier_of and display_string_of: EDG keeps ö of an identifier as \u00f6; the program is given its UTF-8, as by GCC
edit.call("interpret.c", [
  # (the same as is_cpp26_local_address_constant: a reference variable is no base of a constant address)
  ["                     type->variant.pointer.is_reference &&\n                     is_addressable_auto_var(vp)))) {\n",
   "                     type->variant.pointer.is_reference && !is_any_reference_type(vp->type) &&\n                     is_addressable_auto_var(vp)))) {\n", 1],
  ["                 type->variant.pointer.is_reference &&\n                 is_addressable_auto_var(vp))) {\n",
   "                 type->variant.pointer.is_reference && !is_any_reference_type(vp->type) &&\n                 is_addressable_auto_var(vp))) {\n", 1],
  ["static a_boolean make_reflective_string_view(\n",
   "static a_const_char *nfcxx_ucn_to_utf8(a_const_char *str)\n{\n" \
   "  static char *buf;\n  static size_t cap;\n  size_t n = strlen(str) + 1;\n  char *o;\n" \
   "  if (strstr(str, \"\\\\u\") == NULL && strstr(str, \"\\\\U\") == NULL) return str;\n" \
   "  if (n > cap) buf = (char *)realloc(buf, cap = n * 2);\n  if (buf == NULL) return str;\n" \
   "  for (o = buf; *str != 0;) {\n" \
   "    int digits = str[0] != '\\\\' ? 0 : str[1] == 'u' ? 4 : str[1] == 'U' ? 8 : 0, k = 0;\n    unsigned long c = 0;\n" \
   "    while (k < digits && isxdigit((unsigned char)str[2 + k])) k++;\n" \
   "    if (digits != 0 && k == digits) {\n" \
   "      for (k = 0; k < digits; k++) c = c * 16 + (unsigned long)(str[2 + k] <= '9' ? str[2 + k] - '0' : (str[2 + k] | 32) - 'a' + 10);\n" \
   "      o += unicode_to_utf8(c, (unsigned char *)o);\n      str += 2 + digits;\n" \
   "    } else {\n      if (*str == '\\\\' && str[1] != 0) *o++ = *str++;   /* (an escaped backslash of a literal in the text) */\n      *o++ = *str++;\n    }\n" \
   "  }\n  *o = 0;\n  return buf;\n}\n\n\nstatic a_boolean make_reflective_string_view(\n", 1],
  ["  a_byte_count  length = (a_byte_count)strlen(str);\n  a_byte        *chars;\n",
   "  a_const_char  *text = nfcxx_ucn_to_utf8(str);\n  a_byte_count  length = (a_byte_count)strlen(text);\n  a_byte        *chars;\n" \
   "  a_boolean     nfcxx_unsigned = skip_typerefs(char_type) == skip_typerefs(eff_char8_t_type());\n", 1],
  ["      set_integer_value(value, (a_host_large_integer)str[k]);\n",
   "      set_integer_value(value, nfcxx_unsigned ? (a_host_large_integer)(unsigned char)text[k] : (a_host_large_integer)text[k]);\n", 1],
  # An evaluation that fails inside a constructor leaves the storage stack of the failed part, whose list of destructions does not have
  # the entry saved before it (a long static const array of structs of std::string in C++20 ran off its end).
  ["  while (*p_dlist != saved_dlist) {\n    a_constexpr_destruction  *dlist = *p_dlist;\n    if (dlist->dip == NULL) {\n",
   "  while (*p_dlist != saved_dlist && *p_dlist != NULL) {\n    a_constexpr_destruction  *dlist = *p_dlist;\n    if (dlist->dip == NULL) {\n", 1],
  # a narrow character is signed in the interpreter; the name given to data_member_spec is spelled as the lexer spells identifiers
  ["  conv_integer_value_to_host_large_integer(cp, /*is_signed=*/FALSE, &val,\n                                           &ovfl);\n  check_assertion(!ovfl);\n  return val;\n",
   "  conv_integer_value_to_host_large_integer(cp, /*is_signed=*/TRUE, &val,\n                                           &ovfl);\n  check_assertion(!ovfl);\n  return val;\n", 1],
  ["                                       &call_node->position, &spec->name);\n        break;\n",
   "                                       &call_node->position, &spec->name);\n" \
   "        if (result && spec->name != NULL) {\n          sizeof_t len = strlen(spec->name), k;\n" \
   "          for (k = 0; k < len && (unsigned char)spec->name[k] < 0x80; k++) {}\n" \
   "          if (k < len) {\n            a_const_char *id = make_canonical_identifier(spec->name, &len, /*force_ucn=*/FALSE);\n" \
   "            char *copy = alloc_text_of_string_literal(len + 1);\n            memcpy(copy, id, len);\n            copy[len] = 0;\n" \
   "            spec->name = copy;\n          }\n        }\n        break;\n", 1],
  # (the two views of a name have elements of different values: each its own array)
  ["  get_mapped_ptr(&persistent_map, str, chars);\n  if (chars == NULL) {\n    an_integer_value  *value;\n",
   "  if (nfcxx_unsigned) str++;\n  get_mapped_ptr(&persistent_map, str, chars);\n  if (chars == NULL) {\n    an_integer_value  *value;\n", 1],
  ["      conv_integer_value_to_host_large_integer(chars+k, /*is_signed=*/FALSE,\n                                               &char_val, &ovfl);\n      check_assertion(!ovfl);\n      val[k] = (a_const_char)char_val;\n",
   "      conv_integer_value_to_host_large_integer(chars+k, /*is_signed=*/TRUE,\n                                               &char_val, &ovfl);\n      check_assertion(!ovfl);\n      val[k] = (a_const_char)char_val;\n", 1]], patched: true)
edit.call("expr.c", [
  # GCC passes a class object itself to an asm: a conversion function of the class is not called (Highway's `"+r"(output)` of a float16_t).
  ["  if (!C_mode() && !is_memory_operand &&\n      is_class_struct_union_type(result.type)) {\n    try_to_convert_class_operand_to_builtin_type(\n",
   "  if (!C_mode() && !is_memory_operand && !gnu_mode &&\n      is_class_struct_union_type(result.type)) {\n    try_to_convert_class_operand_to_builtin_type(\n", 1],
  # `T(s)` of an aggregate T in C++20, where s has an explicit operator T: that conversion, not the initialization of T's first base or
  # member with s (abseil's btree: `std::less<std::string>(key_comp())`).
  ["  if (*aggr_init) {\n    an_init_component_ptr braced_init =\n",
   "  if (*aggr_init && *arg_list != NULL && (*arg_list)->next == NULL && is_expression_component(*arg_list) && is_class_struct_union_type(dest_type)) {\n" \
   "    an_operand   *nfcxx_op = operand_of_arg_list_elem(*arg_list);\n    a_conv_descr nfcxx_conv;\n    a_boolean    nfcxx_ambiguous = FALSE;\n" \
   "    if (is_class_struct_union_type(nfcxx_op->type) &&\n" \
   "        conversion_from_class_possible(nfcxx_op, dest_type, (a_builtin_type_kind_set)BTK_NONE, FALSE, FALSE, FALSE, NULL, FALSE, CCO_DEFAULT,\n" \
   "                                       &nfcxx_conv, &nfcxx_ambiguous, (a_candidate_function_ptr *)NULL)) *aggr_init = FALSE;\n  }\n" \
   "  if (*aggr_init) {\n    an_init_component_ptr braced_init =\n", 1],
  # `^^E` of a template parameter is the type it stands for: a template argument is a type, not the alias it was written with (magic_enum's
  # `type_name<std::decay_t<E>>` was named "decay_t").
  ["        a_decl_parse_state  dps;\n        init_decl_parse_state(&dps);\n        dps.is_reflected_type = TRUE;\n        type_name_full(&dps);\n",
   "        a_decl_parse_state  dps;\n" \
   "        a_boolean           nfcxx_type_param = curr_token == tok_identifier && locator_for_curr_id.specific_symbol != NULL &&\n" \
   "                                               locator_for_curr_id.specific_symbol->is_template_param;\n" \
   "        init_decl_parse_state(&dps);\n        dps.is_reflected_type = TRUE;\n        type_name_full(&dps);\n" \
   "        if (nfcxx_type_param) dps.type = skip_typedefs(dps.type);\n", 1],
  [%(#include "statements.h"\n), %(#include "statements.h"\n#{pretty}), 1],
  # A pointer to member function that is a constant, cast with no object, (void *)(&C::f): GCC gives the address of C::f, virtual or not
  # (libstdc++'s time_get::get compares with it).
  ["    if (bound_function_selector->is_dummy_lvalue) {\n      expr_pos_warning(ec_conv_of_unbound_pm_to_func_ptr",
   "    if (bound_function_selector->is_dummy_lvalue && is_constant_node(pm_node) &&\n" \
   "        constant_is(node_constant(pm_node), ck_ptr_to_member) && node_constant(pm_node)->variant.ptr_to_member.is_function_ptr &&\n" \
   "        node_constant(pm_node)->variant.ptr_to_member.variant.routine != NULL) {\n" \
   "      an_expr_node_ptr addr = function_rvalue_expr(node_constant(pm_node)->variant.ptr_to_member.variant.routine);\n" \
   "      make_expression_operand(add_cast_if_necessary(addr, type_cast_to), operand);\n" \
   "      restore_operand_details(operand, &orig_operand);\n      operand->bound_function = FALSE;\n    }\n" \
   "    if (bound_function_selector->is_dummy_lvalue) {\n      expr_pos_warning(ec_conv_of_unbound_pm_to_func_ptr", 1],
  # A lambda in the operand of __builtin_constant_p (Catch2's CHECK) is one before C++20 too: GCC does not call the operand unevaluated.
  ["  } else if (!lambda_allowed_in_uneval_context &&\n             !curr_expr_is_potentially_evaluated()) {\n",
   "  } else if (!lambda_allowed_in_uneval_context && nfcxx_constant_p_depth == 0 &&\n             !curr_expr_is_potentially_evaluated()) {\n", 1],
  ["/* Forward declarations. */\nstatic void fix_up_dynamic_init_dtors(void);\n",
   "/* Forward declarations. */\nstatic int nfcxx_constant_p_depth;\nstatic void fix_up_dynamic_init_dtors(void);\n", 1],
  ["      scan_expr(&arg, PREC_LOWEST, EOPT_DISALLOW_COMMA_OPERATOR);\n    } else {\n      /* Convert the previously-scanned expression to an_operand form. */\n",
   "      if (bfk == bfk_constant_p) nfcxx_constant_p_depth++;\n      scan_expr(&arg, PREC_LOWEST, EOPT_DISALLOW_COMMA_OPERATOR);\n" \
   "      if (bfk == bfk_constant_p) nfcxx_constant_p_depth--;\n    } else {\n      /* Convert the previously-scanned expression to an_operand form. */\n", 1],
  ["  begin_template_arg_list_traversal(tpp, tap, &tpp, &tap);\n  for (; tap != NULL; advance_to_next_template_arg(&tpp, &tap)) {\n    a_type_ptr        param_constant_type = NULL;\n",
   "  if (nfcxx_gcc_text) begin_special_variadic_template_arg_list_traversal(tpp, tap, &tpp, &tap);\n" \
   "  else begin_template_arg_list_traversal(tpp, tap, &tpp, &tap);\n" \
   "  for (; tap != NULL; nfcxx_gcc_text ? special_variadic_advance_to_next_template_arg(&tpp, &tap) : advance_to_next_template_arg(&tpp, &tap)) {\n" \
   "    a_type_ptr        param_constant_type = NULL;\n    a_boolean         nfcxx_pack = nfcxx_gcc_text && tap->kind == (a_templ_arg_kind)tak_start_of_pack_expansion;\n", 1],
  # (during an instantiation the parameter's symbol is the argument; the parameter's own constant has the declared type)
  ["      param_constant_type = tpp->param_symbol->variant.constant->type;\n",
   "      param_constant_type = nfcxx_gcc_text && tpp->variant.constant.ptr != NULL ? tpp->variant.constant.ptr->type\n" \
   "                                                                               : tpp->param_symbol->variant.constant->type;\n", 1],
  ["    put_str_to_temp_text_buffer(param_name);\n    if (param_constant_type != NULL) {\n",
   "    if (nfcxx_pack && param_constant_type != NULL) put_str_to_temp_text_buffer(\"...\");\n" \
   "    put_str_to_temp_text_buffer(param_name);\n    if (param_constant_type != NULL) {\n", 1],
  ["    put_str_to_temp_text_buffer(\" = \");\n    form_a_template_arg(tap, octl);\n",
   "    put_str_to_temp_text_buffer(\" = \");\n    if (nfcxx_pack) {\n      a_template_arg_ptr element = tap->next;\n      put_ch_to_temp_text_buffer('{');\n" \
   "      for (; element != NULL && element->is_pack_element; element = element->next) {\n" \
   "        if (element != tap->next) put_str_to_temp_text_buffer(\", \");\n        form_a_template_arg(element, octl);\n      }\n" \
   "      put_ch_to_temp_text_buffer('}');\n      continue;\n    }\n    form_a_template_arg(tap, octl);\n", 1],
  # (a scoped enum of a class template has its enumerators once they are needed: here, for their names)
  ["  clear_il_to_str_output_control_block(&octl);\n  octl.output_str = put_str_to_temp_text_buffer_octl;\n  octl.suppress_typedefs = TRUE;\n  pos_in_temp_text_buffer = 0;\n",
   "  if (gpp_mode && !clang_mode) {\n    a_template_arg_ptr arg;\n" \
   "    for (arg = rp->template_arg_list; arg != NULL; arg = arg->next) {\n" \
   "      if (arg->kind == (a_templ_arg_kind)tak_nontype && arg->variant.constant != NULL && is_enum_type(arg->variant.constant->type)) {\n" \
   "        instantiate_template_enum_if_needed(skip_typerefs(arg->variant.constant->type));\n      }\n    }\n  }\n" \
   "  clear_il_to_str_output_control_block(&octl);\n  octl.output_str = put_str_to_temp_text_buffer_octl;\n  octl.suppress_typedefs = TRUE;\n  pos_in_temp_text_buffer = 0;\n" \
   "  nfcxx_gcc_text = gpp_mode && !clang_mode;\n", 1],
  ["    if (rp->is_declared_constexpr) {\n      put_str_to_temp_text_buffer(\"constexpr \");\n",
   "    if (rp->is_consteval) {\n      put_str_to_temp_text_buffer(\"consteval \");\n    } else if (rp->is_declared_constexpr) {\n      put_str_to_temp_text_buffer(\"constexpr \");\n", 1],
  ["  put_ch_to_temp_text_buffer('\\0');\n  return temp_text_buffer;\n}  /* get_pretty_function_name */\n",
   "  put_ch_to_temp_text_buffer('\\0');\n  if (nfcxx_gcc_text) {\n    nfcxx_gcc_pointers(temp_text_buffer);\n" \
   "    pos_in_temp_text_buffer = strlen(temp_text_buffer) + 1;\n    nfcxx_gcc_text = 0;\n  }\n  return temp_text_buffer;\n}  /* get_pretty_function_name */\n", 1]], patched: true)
edit.call("lower_c99.c", [
  [%(#include "exprutil.h"\n), %(#include "exprutil.h"\n#{cint}), 1],
  ["      if (vla_enabled && is_vla_type(type_pointed_to(expr->type))) {\n", # `int += pointer`
   "      if (vla_enabled && is_pointer_type(expr->type) && is_vla_type(type_pointed_to(expr->type))) {\n", 1],
  ["/* Pointers to lowered versions of complex types, once allocated. */\n",
   "static a_boolean nfcxx_cint_lower(an_expr_node_ptr expr);\nstatic a_type_ptr nfcxx_cint_types[NFCXX_CINT_KINDS];\n" \
   "static a_const_char *const nfcxx_cint_names[NFCXX_CINT_KINDS] = {\n" \
   "  \"_Complex_char\", \"_Complex_signed_char\", \"_Complex_unsigned_char\", \"_Complex_short\", \"_Complex_unsigned_short\", \"_Complex_int\",\n" \
   "  \"_Complex_unsigned_int\", \"_Complex_long\", \"_Complex_unsigned_long\", \"_Complex_long_long\", \"_Complex_unsigned_long_long\"};\n" \
   "/* Pointers to lowered versions of complex types, once allocated. */\n", 1],
  ["  a_type_ptr  result = NULL;\n\n  fkind = map_extended_float_kinds(fkind);\n",
   "  a_type_ptr  result = NULL;\n\n  if (is_cint_kind(fkind)) {\n    int ci = (int)fkind - (int)fk_ci_first;\n" \
   "    if (nfcxx_cint_types[ci] == NULL) nfcxx_cint_types[ci] = make_lowered_complex_type(fkind, nfcxx_cint_names[ci]);\n" \
   "    return nfcxx_cint_types[ci];\n  }\n  fkind = map_extended_float_kinds(fkind);\n", 1],
  ["  lowered_complex_float16 = NULL;\n", "  lowered_complex_float16 = NULL;\n  for (int ci = 0; ci < NFCXX_CINT_KINDS; ++ci) nfcxx_cint_types[ci] = NULL;\n", 1],
  [%(  lower_c99_complex_type((a_float_kind)fk_std_float128, "_Complex_float128");\n),
   %(  lower_c99_complex_type((a_float_kind)fk_std_float128, "_Complex_float128");\n) \
   "  for (int ci = 0; ci < NFCXX_CINT_KINDS; ++ci) lower_c99_complex_type((a_float_kind)((int)fk_ci_first + ci), nfcxx_cint_names[ci]);\n", 1],
  ["  rout_name = select_name_from_float_kind(fkind, routine_names);\n  op_node = make_prototyped_runtime_call(\n",
   "  if (is_cint_kind(fkind)) {\n    op_node = make_operator_node((an_expr_operator_kind)(op == eok_post_incr || op == eok_pre_incr ? eok_add : eok_subtract),\n" \
   "                                 return_type, op1_for_argument);\n    (void)nfcxx_cint_lower(op_node);\n  } else {\n" \
   "  rout_name = select_name_from_float_kind(fkind, routine_names);\n  op_node = make_prototyped_runtime_call(\n", 1],
  ["                    return_type, return_type, return_type,\n                    op1_for_argument);\n",
   "                    return_type, return_type, return_type,\n                    op1_for_argument);\n  }\n", 1],
  ["static void lower_c99_jmultiply(an_expr_node_ptr  expr)\n", %(#include "nfcxx_cint_lower.h"\n#include "nfcxx_complex_lower.h"\n\nstatic void lower_c99_jmultiply(an_expr_node_ptr  expr)\n), 1],
  [body["void lower_c99_complex_cast"],
   "  if (!il_identical_types(skip_typerefs(expr->variant.operation.operands->type), skip_typerefs(expr->type)) && nfcxx_cint_lower_cast(expr)) return;\n", 1],
  *%w[c99_xnegate c99_xadd c99_xsubtract c99_xmultiply c99_xdivide c99_xeq c99_xne xconj].map do |f|
    mixed = %w[c99_xadd c99_xsubtract c99_xmultiply c99_xdivide].include?(f) ? "  if (nfcxx_cx_lower_mixed(expr)) return;\n" : ""
    [body["void lower_#{f}"], "  if (nfcxx_cint_lower(expr)) return;\n#{mixed}", 1]
  end,
  # complex operations with a real operand (be/nfcxx_complex_lower.h): their routines, and the mark on an implicit conversion
  ["/* Pointers to lowered versions of complex types, once allocated. */\n",
   "static a_boolean nfcxx_cx_lower_mixed(an_expr_node_ptr expr);\n/* Pointers to lowered versions of complex types, once allocated. */\n", 1],
  ["                xdivide_routine[NUM_COMPLEX_FLOAT_KINDS];\n",
   "                xdivide_routine[NUM_COMPLEX_FLOAT_KINDS];\nSTATIC_THREAD a_routine_ptr\n                nfcxx_cx_routine[7][NUM_COMPLEX_FLOAT_KINDS];\n", 1],
  ["      pch_array_saved_var_array_elem(xdivide_routine),\n",
   "      pch_array_saved_var_array_elem(xdivide_routine),\n      pch_array_saved_var_array_elem(nfcxx_cx_routine),\n", 1],
  ["  register_trans_unit_array(xdivide_routine);\n",
   "  register_trans_unit_array(xdivide_routine);\n  register_trans_unit_array(nfcxx_cx_routine);\n", 1],
  ["      xdivide_routine[k] = NULL;\n",
   "      xdivide_routine[k] = NULL;\n      for (int op = 0; op < 7; ++op) nfcxx_cx_routine[op][k] = NULL;\n", 1],
  ["  real_part->next = imag_part;\n\n  pair = ", "  nfcxx_cint_constant_parts(fkind, constant, real_part, imag_part);\n  real_part->next = imag_part;\n\n  pair = ", 1]])
# Precompiled headers via --preinclude (-include X, CMake's target_precompile_headers): a single X.gch built from a
# stub in a build/temp directory must be reusable by sources in any subdirectory, since preincluded headers resolve
# their own relative includes against the header's directory rather than primary_source_file_name's directory.
# (patched: lower_il.c has edits from above)
edit.call("lower_il.c", [
  ["      operand_node = expr->variant.operation.operands;\n      op = expr->variant.operation.kind;\n      /* Look for some special cases",
   "#if LOWER_COMPLEX\n      nfcxx_cx_unconvert(expr);\n#endif\n      operand_node = expr->variant.operation.operands;\n      op = expr->variant.operation.kind;\n      /* Look for some special cases", 1],
  # a compound assignment to a complex with a real operand (unconverted above): the operation is still a complex one
  ["  operation_type = compound_assignment_operation_type(expr);\n",
   "  operation_type = compound_assignment_operation_type(expr);\n#if LOWER_COMPLEX\n" \
   "  if (is_complex_type(op1->type) && is_real_floating_type(op2->type)) {\n" \
   "    operation_type = complex_type(skip_typerefs(op2->type)->variant.float_kind);\n  }  /* if */\n#endif\n", 1]], patched: true)
edit.call("lower_c99.h", [
  ["void lower_c99_operator(", "void nfcxx_cx_unconvert(an_expr_node_ptr expr);\nvoid lower_c99_operator(", 1]])
edit.call("exprutil.c", [
  # a complex constant converted from a real operand of complex arithmetic is marked (be/nfcxx_complex_lower.h)
  [/(void change_binary_operand_types\(.*?\n  \{\n)(    if \(!is_error_type\(type\)\) \{\n.*?)(\n    \}  \/\* if \*\/\n  \}  \/\* if \*\/\n\}  \/\* change_binary_operand_types \*\/\n)/m,
   ->(m) do
     "#{m[1]}    a_boolean nfcxx_real[2] = {operand_1 != NULL && is_arithmetic_or_enum_type(operand_1->type) && !is_nonreal_floating_type(operand_1->type),\n" \
     "                               is_arithmetic_or_enum_type(operand_2->type) && !is_nonreal_floating_type(operand_2->type)};\n" \
     "#{m[2]}\n      if (is_complex_type(type) && (op == eok_add || op == eok_subtract || op == eok_multiply || op == eok_divide)) {\n" \
     "        an_operand *nfcxx_operands[2] = {operand_1, operand_2};\n" \
     "        for (int i = 0; i < 2; ++i) {\n" \
     "          if (nfcxx_real[i] && is_constant_operand(nfcxx_operands[i]) && nfcxx_operands[i]->variant.constant.kind == ck_complex) {\n" \
     "            nfcxx_operands[i]->variant.constant.implicit_cast = TRUE;\n          }\n        }\n      }#{m[3]}"
   end, 1]], patched: true)
# __builtin_bit_cast in a constant expression from or to std::bfloat16_t: the value is a float inside the interpreter, the
# upper two bytes of which are the target's (little-endian)
edit.call("interpret.c", [
  ["           in target layout). */\n        for (unsigned int i = 0; i < tp->size; i++) {\n",
   "           in target layout). */\n        if (skip_typerefs(tp)->variant.float_kind == fk_std_bfloat16) src_storage += 2;\n" \
   "        for (unsigned int i = 0; i < tp->size; i++) {\n", 1],
  ["      case tk_float:\n        for (unsigned int i = 0; i < tp->size; i++) {\n          if (*src_bitmap++ != all_bits_on) {\n",
   "      case tk_float:\n        if (skip_typerefs(tp)->variant.float_kind == fk_std_bfloat16) {\n" \
   "          *dest_storage++ = 0;\n          *dest_storage++ = 0;\n        }  /* if */\n" \
   "        for (unsigned int i = 0; i < tp->size; i++) {\n          if (*src_bitmap++ != all_bits_on) {\n", 1]], patched: true)
edit.call("pch.c", [
  ["  ptr = pch_read_string();\n  if (result) {\n    /* If the current directory matches, check the directory associated\n       with the primary source file. */\n",
   "  ptr = pch_read_string();\n  if (result && preinclude_file_list == NULL) {\n    /* If the current directory matches, check the directory associated\n       with the primary source file (skipped for --preinclude PCHs). */\n", 1]])
# Layout-compatible classes, as gcc has them: the members a standard-layout class has from its bases count, and one class has them all
# (`struct Iter : Untyped {}` and Untyped; protobuf's map iterators).
edit.call("types.c", [
  ["static a_boolean base_classes_are_layout_compatible(a_type_ptr tp1,\n",
   <<~'C' + "static a_boolean base_classes_are_layout_compatible(a_type_ptr tp1,\n", 1],
     static a_field_ptr nfcxx_layout_fields(a_type_ptr  tp)
     /*
     Return the first nonstatic data member of the standard-layout class tp, its own or that of the one base class that has any.
     */
     {
       a_field_ptr       fp = next_proper_initializable_field(fields_of(tp));
       a_base_class_ptr  bcp;

       if (fp == NULL && is_class_or_struct(tp)) {
         for (bcp = direct_base_classes_of(tp); fp == NULL && bcp != NULL; bcp = bcp->next_direct) {
           fp = nfcxx_layout_fields(skip_typerefs(bcp->type));
         }  /* for */
       }  /* if */
       return fp;
     }  /* nfcxx_layout_fields */


   C
  ["    } else if (cssp1->standard_layout && cssp2->standard_layout &&\n               base_classes_are_layout_compatible(tp1, tp2)) {\n      a_field_ptr  fp1 = fields_of(tp1), fp2;\n",
   "    } else if (cssp1->standard_layout && cssp2->standard_layout &&\n               (gnu_mode || base_classes_are_layout_compatible(tp1, tp2))) {\n      a_field_ptr  fp1 = fields_of(tp1), fp2;\n", 1],
  ["      fp1 = next_proper_initializable_field(fp1);\n      fp2 = next_proper_initializable_field(fields_of(tp2));\n      if (is_class_or_struct(tp1)",
   "      fp1 = gnu_mode ? nfcxx_layout_fields(tp1) : next_proper_initializable_field(fp1);\n      fp2 = gnu_mode ? nfcxx_layout_fields(tp2) : next_proper_initializable_field(fields_of(tp2));\n      if (is_class_or_struct(tp1)", 1]], patched: true)
# The "v" constraint, any vector register with AVX-512's: the registers of "x" are among them (Highway).
edit.call("extasm.c", [
  ["      case 'x':\n        ck = (an_asm_operand_constraint_kind)aoc_reg_sse;", "      case 'v':\n      case 'x':\n        ck = (an_asm_operand_constraint_kind)aoc_reg_sse;", 1]])
RB
# 1d. The dates and file names of reproducible output (be/nfcxx_repro.h), on top of the edits above
ruby "$root/scripts/edg-repro.rb" "$src/src" "$tree/src"

# 2. Macro config. Same lowering options as linux-gcc-release, but the C back end (and its C++ sibling) off.
cat > "$tree/cmake/macro-conf/nfcxx-pathb/base.cmakedef" <<'CFG'
import <linux-gcc-release/base>
CFG
cat > "$tree/cmake/macro-conf/nfcxx-pathb/cpfe.cmakedef" <<'CFG'
# nfcxx Path B harness. The EDG C-generating back end is off; nfcxx_be.c defines back_end() instead.
BACK_END_IS_C_GEN_BE=0
BACK_END_IS_CP_GEN_BE=0
# IL lowering stays on, so the back end sees the lowered IL the C generator would see.
DO_IL_LOWERING=1
# Variable-length arrays are lowered by the front end, as the C generator's configuration does: the storage is a
# __vla_alloc call (EDG runtime, libC.a, malloc based) at the declaration and a __vla_dealloc call at every exit from
# the scope (end of block, break/continue/goto/return, and the EH cleanup list). QBE has no stack save/restore, so
# the earlier scheme (QBE alloc16, never released) could not free VLA storage at block exit.
LOWER_VARIABLE_LENGTH_ARRAYS=1
# The text of `#pragma omp` lines reaches the back end (1c above)
INCLUDE_UNRECOGNIZED_PRAGMAS_IN_IL=1
# g++'s -ftemplate-depth, 900 (EDG: 64). scripts/edg-repro.cmake has the same for the other front end. 300 in the browser: about
# 600 levels fill a JavaScript engine's stack, and a recursion without an end has to be an error of the source there too.
DEFAULT_MAX_PENDING_INSTANTIATIONS=@DEPTH@
import <support/platform/linux/cpfe>
import <support/build-type/release/cpfe>
CFG
depth=900; [ "$emscripten" != 1 ] || depth=300
sed -i.bak "s/=@DEPTH@$/=$depth/" "$tree/cmake/macro-conf/nfcxx-pathb/cpfe.cmakedef" && rm -f "$tree/cmake/macro-conf/nfcxx-pathb/cpfe.cmakedef.bak"
# Exception handling (docs/notes/pathb-zero-cost-eh.md). PATHB_EH=tables (the default): zero-cost exception handling,
# EDG's "partial lowering" EH scheme: try, catch and throw stay in the IL; the cleanups are described by the region table
# EDG's portable scheme builds (with stack-offset handles), and leck_cleanup_state nodes say which region is current. There
# is no EH stack and no __eh_curr_region: the back end (be/nfcxx_ir_eh.h) turns the region chains into landing pads, and
# throw/catch into the Itanium C++ ABI runtime's calls (libstdc++). PATHB_EH=frames: EDG's portable lowering (an EH stack
# of runtime frames, setjmp/longjmp, EDG's runtime in libC.a). The scheme is recorded next to cpfe: cmake/bin/eh-tables
# exists in a tables harness (scripts/pathb-ldrt.rb, the driver and the emitters read it).
# On macOS the tables are Mach-O (QBE's __gcc_except_tab and the CFI of arm64 Apple, with libc++abi's personality). ld64
# reads no linker script, so scripts/pathb-ldrt.rb prints one archive there, and the links name libc++ (-lc++), not libC.a.
pathb_eh_default=tables
pathb_eh=${PATHB_EH:-$pathb_eh_default}
case $pathb_eh in tables|frames) ;; *) echo "setup-pathb: PATHB_EH must be tables or frames, not '$pathb_eh'" >&2; exit 2 ;; esac
if [ "$pathb_eh" = tables ]; then
cat >> "$tree/cmake/macro-conf/nfcxx-pathb/cpfe.cmakedef" <<'CFG'
DO_FULL_PORTABLE_EH_LOWERING=0
GENERATE_EH_TABLES=1
NFCXX_ITANIUM_EH_TYPEINFO=1
CFG
fi
if [ "$emscripten" != 1 ]; then  # native host: SoftFloat from the host C compiler; the wasm build is below
# Floating point: SoftFloat (EDG's USE_SOFTFLOAT, as its Windows configuration) on every host. Without it EDG takes the
# host's float128 (defines_linux.h), which Apple clang lacks on arm64. Berkeley SoftFloat 3e, pinned, with x86's NaN
# rules (8086-SSE), built with the host C compiler into build/softfloat-native.
sf=$root/build/softfloat-native
sf_commit=497c81c1f5016dc6ef5b3219ece2f3c261d4d8f1; sf_config=${PATHB_SOFTFLOAT_CONFIG:-Linux-x86_64-GCC}
sf_cc=${CC:-cc}; sf_ar=${AR:-ar}
# PATHB_SOFTFLOAT_SRC: a source tree of that commit to copy, in place of the clone (nix/package.nix: a build without a network)
if [ ! -f "$sf/build/$sf_config/softfloat.a" ] ||
   { [ -z "${PATHB_SOFTFLOAT_SRC:-}" ] && [ "$(git -C "$sf" rev-parse HEAD 2>/dev/null)" != $sf_commit ]; }; then
  command -v "$sf_cc" >/dev/null || { echo "setup-pathb: $sf_cc is not on PATH" >&2; exit 1; }
  if [ -n "${PATHB_SOFTFLOAT_SRC:-}" ]; then rm -rf "$sf"; mkdir -p "$sf"; cp -r "$PATHB_SOFTFLOAT_SRC/." "$sf"; chmod -R u+w "$sf"; else clone_softfloat; fi
  make -s -C "$sf/build/$sf_config" -j"${PATHB_JOBS:-4}" MAKELIB="$sf_ar crs \$@" \
    COMPILE_C="$sf_cc -c -Werror-implicit-function-declaration -DSOFTFLOAT_FAST_INT64 \$(SOFTFLOAT_OPTS) \$(C_INCLUDES) -O2 -o \$@"
fi
export EDG_SOFTFLOAT_INCLUDE_PATH=$sf/source/include EDG_SOFTFLOAT_LIB_PATH=$sf/build/$sf_config/softfloat.a
cat >> "$tree/cmake/macro-conf/nfcxx-pathb/base.cmakedef" <<'CFG'
USE_SOFTFLOAT=1
USE_FLOAT128_FOR_HOST_FP_VALUE=0
USE_QUADMATH_LIBRARY=0
CFG
# The target is x86-64 for every host: EDG otherwise infers the x86 asm extensions from the host compiler's macros
# (__x86_64 in lang_feat.h), so an arm64 host compiles nfcxx_ir.c without the x86 asm operand classes it names
# (aoc_reg_a, aoc_cc, ...). Path B emits x86-64 code (pathb-cc), so the front end parses x86 asm for that target on
# every host. On an x86-64 Linux host these are the values EDG already infers.
cat >> "$tree/cmake/macro-conf/nfcxx-pathb/cpfe.cmakedef" <<'CFG'
TARG_SUPPORTS_X86_64=1
GNU_X86_ASM_EXTENSIONS_ALLOWED=1
GNU_X86_ATTRIBUTES_ALLOWED=1
# Fixed virtual base for EDG's mmap memory regions so native precompiled headers (--create_pch / --use_pch) remap
# reliably under ASLR without colliding with ld.so or heap mappings; EDG falls back to system addresses if busy.
USE_MMAP_FOR_MEMORY_REGIONS=1
USE_FIXED_ADDRESS_FOR_MMAP=1
FIXED_ADDRESS_FOR_MMAP=0x1000000000ULL
CFG
fi
if [ "$emscripten" = 1 ]; then
  # Floating point: SoftFloat (EDG's USE_SOFTFLOAT, as its Windows configuration), not the host's types. Without it EDG
  # keeps a target long double (x86-64's 80-bit x87 format) in the host's long double, which on wasm32 is binary128
  # (float_pt.c: fetch_host_fp_value, the comment in store_host_fp_value). Berkeley SoftFloat 3e, pinned, with x86's
  # NaN rules (8086-SSE), built with emcc into build/softfloat.
  # The SoftFloat configuration of the target (x86-64 NaN rules), not of the host: its build directory in the pinned checkout.
  sf=$root/build/softfloat; sf_commit=497c81c1f5016dc6ef5b3219ece2f3c261d4d8f1; sf_config=${PATHB_SOFTFLOAT_CONFIG:-Linux-x86_64-GCC}
  if [ ! -f "$sf/build/$sf_config/softfloat.a" ] || [ "$(git -C "$sf" rev-parse HEAD 2>/dev/null)" != $sf_commit ]; then
    command -v emcc >/dev/null || { echo "setup-pathb: emcc is not on PATH (scripts/setup-emsdk.sh, then source its env)" >&2; exit 1; }
    clone_softfloat
    make -s -C "$sf/build/$sf_config" -j"${PATHB_JOBS:-4}" MAKELIB='emar crs $@' \
      COMPILE_C='emcc -c -Werror-implicit-function-declaration -DSOFTFLOAT_FAST_INT64 $(SOFTFLOAT_OPTS) $(C_INCLUDES) -O2 -o $@'
  fi
  export EDG_SOFTFLOAT_INCLUDE_PATH=$sf/source/include EDG_SOFTFLOAT_LIB_PATH=$sf/build/$sf_config/softfloat.a
  # The host integers EDG holds target sizes and offsets in (a_targ_size_t is a_host_large_unsigned) are the host's
  # ptrdiff_t and size_t, 32 bits on wasm32, too small for x86-64's size_t (SIZE_MAX became 2^32 - 1). targ_def.h allows
  # any large host integer there: the tree's copy (never the submodule's) takes the 64-bit ones.
  rm -f "$tree/src/targ_def.h"
  sed -e 's/^typedef a_ptrdiff a_host_large_integer;$/typedef long long a_host_large_integer;  \/* nfcxx: 64-bit on wasm32 *\//' \
      -e 's/^typedef sizeof_t a_host_large_unsigned;$/typedef unsigned long long a_host_large_unsigned;  \/* nfcxx *\//' \
      -e 's/^#define MAX_HOST_LARGE_INTEGER PTRDIFF_MAX$/#define MAX_HOST_LARGE_INTEGER LLONG_MAX/' \
      -e 's/^#define MIN_HOST_LARGE_INTEGER PTRDIFF_MIN$/#define MIN_HOST_LARGE_INTEGER LLONG_MIN/' \
      -e 's/^#define MAX_HOST_LARGE_UNSIGNED SIZE_MAX$/#define MAX_HOST_LARGE_UNSIGNED ULLONG_MAX/' \
      "$src/src/targ_def.h" > "$tree/src/targ_def.h"
  grep -q 'a_host_large_integer;  /\* nfcxx: 64-bit' "$tree/src/targ_def.h" &&
    grep -q 'a_host_large_unsigned;  /\* nfcxx \*/' "$tree/src/targ_def.h" && grep -q 'ULLONG_MAX$' "$tree/src/targ_def.h" \
    || { echo "setup-pathb: targ_def.h patch failed" >&2; exit 1; }
  cat >> "$tree/cmake/macro-conf/nfcxx-pathb/base.cmakedef" <<'CFG'
USE_SOFTFLOAT=1
USE_FLOAT128_FOR_HOST_FP_VALUE=0
USE_QUADMATH_LIBRARY=0
CFG
  # The target is the native build's, x86-64 Linux, which EDG otherwise infers from the host compiler's macros
  # (__linux__ selects defines_linux.h, __x86_64 these flags); a wasm32 host has neither. __linux__ is defined for
  # cpfe's sources below. tests: the IR of the native and of this front end are compared (pathb-wasm-frontend.md).
  cat >> "$tree/cmake/macro-conf/nfcxx-pathb/cpfe.cmakedef" <<'CFG'
TARG_SUPPORTS_X86_64=1
GNU_X86_ASM_EXTENSIONS_ALLOWED=1
GNU_X86_ATTRIBUTES_ALLOWED=1
CFG
  # ... and EDG takes its host's alignments from the target too (defines_linux.h, targ_def.h): these are wasm32's, which
  # the front end checks when it starts (il_alloc.c, check_host_alignment). They lay out its own memory only. A constant
  # is 8-aligned (its 64-bit host integers, below), a pointer 4.
  cat >> "$tree/cmake/macro-conf/nfcxx-pathb/cpfe.cmakedef" <<'CFG'
HOST_ALIGNMENT_REQUIRED=8
HOST_POINTER_ALIGNMENT=4
CFG
  # The largest size_t the front end represents: x86-64's, not the host's ULONG_MAX (targ_def.h's default).
  echo 'TARG_SIZE_T_MAX=18446744073709551615ULL' >> "$tree/cmake/macro-conf/nfcxx-pathb/cpfe.cmakedef"
fi
# arm64 Linux (AAPCS64): wchar_t is unsigned int, not int as on x86-64 and on macOS, and long double is IEEE binary128, not x87's
# format. On an arm64 Mac long double is double. The macros follow in section 3.
if [ "$emscripten" != 1 ]; then
  case "$(uname -s)-$(uname -m)" in
    Linux-aarch64|Linux-arm64)
      cat >> "$tree/cmake/macro-conf/nfcxx-pathb/base.cmakedef" <<'CFG' ;;
TARG_WCHAR_T_INT_KIND=((an_integer_kind)ik_unsigned_int)
FP_LONG_DOUBLE_IS_80BIT_EXTENDED=0
FP_LONG_DOUBLE_IS_BINARY128=1
CFG
    Darwin-arm64)
      cat >> "$tree/cmake/macro-conf/nfcxx-pathb/base.cmakedef" <<'CFG' ;;
FP_LONG_DOUBLE_IS_80BIT_EXTENDED=0
FP_LONG_DOUBLE_IS_BINARY64=1
TARG_SIZEOF_LONG_DOUBLE=8
TARG_ALIGNOF_LONG_DOUBLE=8
TARG_LONG_DOUBLE_FIELD_ALIGNMENT=8
CFG
  esac
fi
cat > "$tree/cmake/macro-conf/nfcxx-pathb/cpfe-cp.cmakedef" <<'CFG'
import <linux-gcc-release/cpfe-cp>
CFG
cat > "$tree/cmake/macro-conf/nfcxx-pathb/cdisp.cmakedef" <<'CFG'
import <linux-gcc-release/cdisp>
CFG

# 3. Base dir (predefined macros, EDG's own headers) as in setup-edg.sh.
base=$out/edg-base
rm -rf "$base"; cp -r "$src/bases/docker/dev-env/gcc" "$base"
# The base's include/ is a relative symlink into the submodule; cp -r copies the link text, which would dangle
# from build/pathb. Point it at the submodule absolutely.
rm -rf "$base/include"; ln -s "$src/include_c++" "$base/include"
# The base's predefined macros are a dump of an x86-64 GCC. On an arm64 host drop the x86-only ones (__x86_64__, __SSE2__, ...)
# and take the host compiler's own (__aarch64__, __ARM_*; on macOS __arm64__ too), as setup-edg.sh does for Linux. With the x86
# ones a program compiled its x86 code, and Apple's headers gave stat the x86-64 symbol stat$INODE64, which arm64 does not have.
# Not __ARM_NEON and the optional __ARM_FEATURE_* (crypto, dot product, ...): code under them includes <arm_neon.h> or
# <arm_acle.h>, whose builtin types EDG does not know, and without them it takes its portable path. __CHAR_UNSIGNED__
# is arm64 Linux's (scripts/pathb-cc.rb has the code follow it); Apple's plain char is signed. On Linux the limits of long double
# and _Float64x are binary128's.
case "$emscripten-$(uname -m)" in
  0-aarch64|0-arm64)
    pm=$base/lib/predefined_macros.txt
    x86_names='__FXSR__|__MMX_WITH_SSE__|__MMX__|__SEG_FS|__SEG_GS|__SSE2_MATH__|__SSE2__|__SSE_MATH__|__SSE__|__amd64|__amd64__|__code_model_small__|__k8|__k8__|__x86_64|__x86_64__|__SIZEOF_FLOAT80__|__i386__|__i386|__WCHAR_(TYPE|MAX|MIN)__'
    fp_names=
    if [ "$(uname -s)" = Linux ]; then fp_names='|(LDBL|FLT64X)_[A-Z0-9_]*|DECIMAL_DIG__'; x86_names="$x86_names|__(LDBL|FLT64X)_[A-Z0-9_]*|__DECIMAL_DIG__"; fi
    { grep '^#' "$pm"
      awk -v x="^($x86_names)\$" '!/^#/ && $3 !~ x' "$pm"
      cc -dM -E -x c++ /dev/null | grep -E '^#define __(aarch64|AARCH64|arm64|ARM_|ARM64_)[A-Za-z0-9_]* ' |
        grep -vE '^#define (__ARM_NEON|__ARM_ACLE|__AARCH64_SIMD__|__ARM_STATE_|__ARM_FEATURE_)' | sed 's/^#define /gnu no  /'
      cc -dM -E -x c++ /dev/null | grep -E '^#define __(ARM_FEATURE_(CLZ|FMA|IDIV|NUMERIC_MAXMIN|UNALIGNED)|CHAR_UNSIGNED__|WCHAR_(TYPE|MAX|MIN)__'"$fp_names"') ' | sed 's/^#define /gnu no  /'
    } > "$pm.new" && mv "$pm.new" "$pm" ;;
esac
# On macOS the program is no Linux one (__linux__, __ELF__, ...), and the limits of long double, the types and limits of <stdint.h>'s
# types and __USER_LABEL_PREFIX__ are the host compiler's.
if [ "$emscripten" != 1 ] && [ "$(uname -s)" = Darwin ]; then
  pm=$base/lib/predefined_macros.txt
  host_names='__LDBL_[A-Z0-9_]*|__DECIMAL_DIG__|__SIZEOF_LONG_DOUBLE__|__WINT_(TYPE|MAX|WIDTH)__|__U?INT(_FAST|_LEAST)?(8|16|32|64)_(TYPE|MAX|WIDTH)__|__USER_LABEL_PREFIX__'
  { awk -v x="^(linux|__linux|__linux__|__gnu_linux__|unix|__unix|__unix__|__ELF__|_GNU_SOURCE|_STDC_PREDEF_H|__code_model_small__|$host_names)\$" \
      '/^#/ || $3 !~ x' "$pm"
    cc -dM -E -x c++ /dev/null | grep -E "^#define ($host_names)( |\$)" | sed 's/^#define /gnu no  /'
  } > "$pm.new" && mv "$pm.new" "$pm"
fi
# mingw64 (--target=mingw64, Path B for Windows x64): MinGW-w64 gcc's predefined macros (scripts/win-predef.rb), as in
# scripts/setup-edg.sh; without MinGW the target has no table and pathb-dump refuses it.
if command -v x86_64-w64-mingw32-gcc >/dev/null; then
  mkdir -p "$base/lib_mingw64" && "$root/scripts/win-predef.rb" --mingw64 "$base/lib_mingw64/predefined_macros.txt"
fi
# linux_csky (bare-metal CK803): csky-elf-g++'s predefined macros, when the toolchain is there (CSKY_PREFIX, as in
# scripts/pathb-cc.rb)
if command -v "${CSKY_PREFIX:-csky-elf-}g++" >/dev/null; then
  mkdir -p "$base/lib_linux_csky" &&
    "$root/scripts/win-predef.rb" --csky "$base/lib_linux_csky/predefined_macros.txt" "${CSKY_PREFIX:-csky-elf-}g++"
fi

cd "$tree"
if [ "$emscripten" = 1 ]; then
  command -v emcc >/dev/null || { echo "setup-pathb: emcc is not on PATH (scripts/setup-emsdk.sh, then source its env)" >&2; exit 1; }
  # A module rather than a program: the page instantiates it per compilation (callMain), with the source, EDG's base
  # directory and the headers in its in-memory file system. The front end recurses deeply on large inputs: a big stack.
  # emcmake runs the build's own tool (mk_errinfo, the error tables) under node.
  # mk_errinfo, a tool the build runs (under node), writes the error tables to the disk: NODERAWFS.
  cat >> "$tree/src/CMakeLists.txt" <<'CM'

# nfcxx (scripts/setup-pathb.sh, PATHB_EMSCRIPTEN=1): cpfe as a module for the browser
target_link_options(mk_errinfo PRIVATE -sNODERAWFS=1)
# __linux__ also selects glibc's __isnan(double) in float_pt.c, which musl does not have: the same test as a builtin
target_compile_definitions(cpfe PRIVATE __linux__=1)
target_compile_options(cpfe PRIVATE "-D__isnan(x)=__builtin_isnan(x)")   # a function-like macro: not a definition
target_link_options(cpfe PRIVATE -sMODULARIZE=1 -sEXPORT_NAME=createCpfe -sINVOKE_RUN=0 -sEXIT_RUNTIME=1
  -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=8MB -sFORCE_FILESYSTEM=1 -sENVIRONMENT=web,worker,node
  -sEXPORTED_RUNTIME_METHODS=callMain,FS,ENV -lnodefs.js)
CM
  EDG_BASE=$base emcmake cmake -G Ninja -S "$tree" -B "$out/cmake" -DCMAKE_BUILD_TYPE=Release \
    -DEDG_MACRO_CONF=nfcxx-pathb >"$out/configure.log" 2>&1 \
    || { tail -30 "$out/configure.log" >&2; exit 1; }
  target=cpfe
else
  EDG_BASE=$base cmake -G Ninja -S "$tree" -B "$out/cmake" -DCMAKE_BUILD_TYPE=Release \
    -DEDG_MACRO_CONF=nfcxx-pathb -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ >"$out/configure.log" 2>&1 \
    || { tail -30 "$out/configure.log" >&2; exit 1; }
  target=bin/cpfe
fi
# glibc's aarch64 jmp_buf is 312 bytes (39 longs); the front end's cmake defines carry the x86-64 size (25 longs) for every
# Linux target, so setjmp in the EH code it generates writes past the EH stack entry and throws abort (the same patch
# as scripts/setup-edg.sh for the eccp build). Native Linux builds on aarch64 hosts only (macOS is unchanged).
if [ "$emscripten" != 1 ] && [ "$(uname -s)" = Linux ]; then
  case "$(uname -m)" in
    aarch64|arm64) sed -i.bak 's/^#define TARG_JMP_BUF_NUM_ELEMENTS 25$/#define TARG_JMP_BUF_NUM_ELEMENTS 39/' "$out/cmake/src/includes/cmake_defines.h" && rm -f "$out/cmake/src/includes/cmake_defines.h.bak" ;;
  esac
fi
cd "$out/cmake"
ninja ${PATHB_JOBS:+-j$PATHB_JOBS} $target >"$out/build.log" 2>&1 || { grep -m20 -B2 -A8 'error' "$out/build.log" >&2; exit 1; }
if [ "$pathb_eh" = tables ]; then : > "$out/cmake/bin/eh-tables"; else rm -f "$out/cmake/bin/eh-tables"; fi
if [ "$emscripten" = 1 ]; then
  echo "Path B cpfe built for the browser: $out/cmake/bin/cpfe.js, cpfe.wasm (base dir: $base)"
else
  echo "Path B cpfe built: $out/cmake/bin/cpfe (base dir: $base)"
  [ ! -e "$root/scripts/qbe-as.rb" ] || ruby "$root/scripts/qbe-as.rb" --quiet || echo "setup-pathb: tools/qbe-as not built: cc assembles" >&2   # else on the first compile
  [ "$(uname -s)" != Linux ] || [ ! -e "$root/scripts/pathb-cg.rb" ] || ruby "$root/scripts/pathb-cg.rb" --quiet || echo "setup-pathb: tools/pathb-cg not built" >&2
fi
[ ! -e "$root/scripts/nix-pins.rb" ] || ruby "$root/scripts/nix-pins.rb" --remind || true   # after a move of 3rd/edg
