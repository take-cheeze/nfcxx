#include "config.h"
#include "ext.h"
#include "diagnostic.h"
#include "edg_tidy_bridge.h"
#include "yaml.h"

#include <climits>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <regex>
#include <sstream>
#include <sys/stat.h>

namespace edgtidy {

std::vector<Extension> &extensions() {
  static std::vector<Extension> kExtensions;
  return kExtensions;
}

static const std::vector<CheckInfo> &builtin_checks() {
  static const std::vector<CheckInfo> kChecks = {
      /* Tier 1 (fast, no headers needed) — 55 checks */
      {"readability-braces-around-statements", 1, true, nullptr},
      {"bugprone-suspicious-semicolon", 1, false, nullptr},
      {"bugprone-macro-parentheses", 1, false, nullptr},
      {"bugprone-macro-repeated-side-effects", 1, false, nullptr},
      {"bugprone-branch-clone", 1, false, nullptr},
      {"bugprone-empty-catch", 1, false, nullptr},
      {"bugprone-assignment-in-if-condition", 2, false, nullptr},
      {"bugprone-suspicious-missing-comma", 1, false, nullptr},
      {"bugprone-assert-side-effect", 1, false, nullptr},
      {"bugprone-suspicious-memset-usage", 1, false, nullptr},
      {"bugprone-sizeof-expression", 2, false, nullptr},
      {"bugprone-dangling-handle", 2, false, nullptr},
      {"bugprone-string-constructor", 2, false, nullptr},
      {"bugprone-inc-dec-in-conditions", 2, false, nullptr},
      {"modernize-use-nullptr", 1, true, nullptr},
      {"modernize-deprecated-headers", 1, true, nullptr},
      {"modernize-use-using", 1, false, nullptr},
      {"modernize-use-bool-literals", 1, false, nullptr},
      {"modernize-redundant-void-arg", 1, true, nullptr},
      {"modernize-avoid-c-arrays", 1, false, nullptr},
      {"modernize-use-emplace", 2, false, nullptr},
      {"modernize-use-starts-ends-with", 1, false, nullptr},
      {"modernize-use-transparent-functors", 1, false, nullptr},
      {"modernize-use-auto", 1, false, nullptr},
      {"modernize-concat-nested-namespaces", 1, false, nullptr},
      {"modernize-make-unique", 1, false, nullptr},
      {"modernize-make-shared", 1, false, nullptr},
      {"readability-else-after-return", 1, false, nullptr},
      {"readability-simplify-boolean-expr", 1, false, nullptr},
      {"readability-redundant-control-flow", 1, false, nullptr},
      {"readability-redundant-access-specifiers", 1, false, nullptr},
      {"readability-uppercase-literal-suffix", 1, true, nullptr},
      {"readability-misleading-indentation", 1, false, nullptr},
      {"readability-duplicate-include", 1, false, nullptr},
      {"readability-named-parameter", 1, false, nullptr},
      {"readability-container-size-empty", 1, true, nullptr},
      {"readability-redundant-smartptr-get", 1, true, nullptr},
      {"readability-redundant-string-cstr", 1, false, nullptr},
      {"readability-string-compare", 1, false, nullptr},
      {"readability-delete-null-pointer", 1, false, nullptr},
      {"readability-avoid-const-params-in-decls", 1, false, nullptr},
      {"readability-isolate-declaration", 1, false, nullptr},
      {"readability-redundant-inline-specifier", 1, false, nullptr},
      {"readability-magic-numbers", 1, false, nullptr},
      {"misc-redundant-expression", 1, false, nullptr},
      {"misc-definitions-in-headers", 1, false, nullptr},
      {"misc-header-include-cycle", 1, false, nullptr},
      {"misc-include-cleaner", 1, false, nullptr},
      {"performance-inefficient-string-concatenation", 2, false, nullptr},
      {"performance-inefficient-vector-operation", 1, false, nullptr},
      {"google-build-using-namespace", 1, false, nullptr},
      {"google-readability-casting", 1, false, nullptr},
      {"google-global-names-in-headers", 1, false, nullptr},
      {"cppcoreguidelines-avoid-goto", 1, false, nullptr},
      {"cppcoreguidelines-macro-usage", 1, false, nullptr},
      {"cppcoreguidelines-pro-type-const-cast", 1, false, nullptr},
      {"cppcoreguidelines-pro-type-reinterpret-cast", 1, false, nullptr},
      {"cppcoreguidelines-pro-type-vararg", 2, false, nullptr},
      {"cppcoreguidelines-no-malloc", 1, false, nullptr},
      /* Wave 3 Tier 1 checks (+28 -> 85 total) */
      {"bugprone-bad-signal-to-kill-thread", 1, false, nullptr},
      {"bugprone-casting-through-void", 2, false, nullptr},
      {"bugprone-chained-comparison", 2, false, nullptr},
      {"bugprone-dynamic-static-initializers", 2, false, nullptr},
      {"bugprone-inaccurate-erase", 2, false, nullptr},
      {"bugprone-incorrect-roundings", 2, false, nullptr},
      {"bugprone-lambda-function-name", 1, false, nullptr},
      {"bugprone-multiple-statement-macro", 1, false, nullptr},
      {"bugprone-not-null-terminated-result", 1, false, nullptr},
      {"bugprone-posix-return", 2, false, nullptr},
      {"bugprone-reserved-identifier", 1, false, nullptr},
      {"bugprone-standalone-empty", 2, false, nullptr},
      {"bugprone-suspicious-include", 1, false, nullptr},
      {"bugprone-suspicious-string-compare", 1, false, nullptr},
      {"bugprone-terminating-continue", 1, false, nullptr},
      {"bugprone-throw-keyword-missing", 2, false, nullptr},
      {"modernize-avoid-bind", 1, false, nullptr},
      {"modernize-replace-auto-ptr", 1, true, nullptr},
      {"modernize-replace-disallow-copy-and-assign-macro", 1, false, nullptr},
      {"modernize-replace-random-shuffle", 1, false, nullptr},
      {"modernize-type-traits", 1, false, nullptr},
      {"readability-container-data-pointer", 1, true, nullptr},
      {"readability-operators-representation", 1, false, nullptr},
      {"readability-redundant-string-init", 1, false, nullptr},
      {"readability-use-std-min-max", 1, false, nullptr},
      {"performance-faster-string-find", 1, true, nullptr},
      {"performance-avoid-endl", 1, true, nullptr},
      {"misc-static-assert", 1, false, nullptr},
      /* Wave 4 Tier 1 checks (+40 -> 125 total) */
      {"performance-inefficient-algorithm", 1, false, nullptr},
      {"performance-type-promotion-in-math-fn", 2, false, nullptr},
      {"modernize-deprecated-ios-base-aliases", 1, false, nullptr},
      {"modernize-loop-convert", 1, false, nullptr},
      {"modernize-macro-to-enum", 1, false, nullptr},
      {"modernize-min-max-use-initializer-list", 1, false, nullptr},
      {"modernize-raw-string-literal", 1, false, nullptr},
      {"modernize-shrink-to-fit", 1, false, nullptr},
      {"modernize-unary-static-assert", 1, true, nullptr},
      {"modernize-use-noexcept", 1, true, nullptr},
      {"modernize-use-scoped-lock", 1, false, nullptr},
      {"modernize-use-std-numbers", 1, false, nullptr},
      {"modernize-use-std-print", 1, false, nullptr},
      {"modernize-use-uncaught-exceptions", 1, true, nullptr},
      {"google-build-explicit-make-pair", 1, false, nullptr},
      {"google-build-namespaces", 1, false, nullptr},
      {"google-runtime-int", 1, false, nullptr},
      {"google-readability-todo", 1, true, nullptr},
      {"misc-uniqueptr-reset-release", 1, false, nullptr},
      {"misc-new-delete-overloads", 1, false, nullptr},
      {"misc-use-anonymous-namespace", 2, false, nullptr},
      {"readability-function-size", 1, false, nullptr},
      {"readability-redundant-casting", 1, false, nullptr},
      {"readability-redundant-preprocessor", 1, false, nullptr},
      {"readability-qualified-auto", 2, false, nullptr},
      {"readability-redundant-function-ptr-dereference", 2, false, nullptr},
      {"readability-container-contains", 1, false, nullptr},
      {"readability-implicit-bool-conversion", 1, false, nullptr},
      {"bugprone-redundant-branch-condition", 2, false, nullptr},
      {"bugprone-signal-handler", 2, false, nullptr},
      {"bugprone-suspicious-memory-comparison", 2, false, nullptr},
      {"bugprone-switch-missing-default-case", 2, false, nullptr},
      {"bugprone-unhandled-self-assignment", 1, false, nullptr},
      {"cppcoreguidelines-avoid-do-while", 1, false, nullptr},
      {"hicpp-no-assembler", 1, false, nullptr},
      {"cert-msc50-cpp", 1, false, nullptr},
      {"cert-msc51-cpp", 2, false, nullptr},
      {"cert-env33-c", 1, false, nullptr},
      {"cert-err34-c", 1, false, nullptr},
      {"cert-flp30-c", 1, false, nullptr},

      /* Tier 2 (semantic EDG IL) — 47 checks */
      {"modernize-use-override", 2, true, nullptr},
      {"modernize-use-equals-default", 2, false, nullptr},
      {"modernize-use-equals-delete", 2, false, nullptr},
      {"modernize-pass-by-value", 2, false, nullptr},
      {"google-explicit-constructor", 2, false, nullptr},
      {"readability-const-return-type", 2, false, nullptr},
      {"readability-convert-member-functions-to-static", 2, false, nullptr},
      {"readability-make-member-function-const", 2, false, nullptr},
      {"misc-unused-parameters", 2, false, nullptr},
      {"misc-unused-using-decls", 2, false, nullptr},
      {"misc-non-private-member-variables-in-classes", 2, false, nullptr},
      {"performance-unnecessary-value-param", 2, false, nullptr},
      {"performance-move-const-arg", 2, false, nullptr},
      {"performance-enum-size", 2, false, nullptr},
      {"performance-for-range-copy", 2, false, nullptr},
      {"performance-no-automatic-move", 2, false, nullptr},
      {"bugprone-narrowing-conversions", 2, false, nullptr},
      {"bugprone-unused-return-value", 2, false, nullptr},
      {"bugprone-virtual-near-miss", 2, false, nullptr},
      {"bugprone-integer-division", 2, false, nullptr},
      {"bugprone-signed-char-misuse", 2, false, nullptr},
      {"bugprone-implicit-widening-of-multiplication-result", 2, false, nullptr},
      {"bugprone-infinite-loop", 2, false, nullptr},
      {"bugprone-bool-pointer-implicit-conversion", 2, false, nullptr},
      {"cppcoreguidelines-virtual-class-destructor", 2, false, nullptr},
      {"cppcoreguidelines-special-member-functions", 2, false, nullptr},
      {"cppcoreguidelines-slicing", 2, false, nullptr},
      /* Wave 3 Tier 2 checks (+10 -> 37 total) */
      {"cppcoreguidelines-avoid-non-const-global-variables", 2, false, nullptr},
      {"cppcoreguidelines-init-variables", 2, false, nullptr},
      {"bugprone-undelegated-constructor", 2, false, nullptr},
      {"bugprone-return-const-ref-from-parameter", 2, false, nullptr},
      {"bugprone-unused-local-non-trivial-variable", 2, false, nullptr},
      {"bugprone-string-integer-assignment", 2, false, nullptr},
      {"misc-const-correctness", 2, false, nullptr},
      {"readability-static-accessed-through-instance", 2, false, nullptr},
      {"performance-unnecessary-copy-initialization", 2, false, nullptr},
      {"modernize-return-braced-init-list", 2, false, nullptr},
      /* Wave 4 Tier 2 checks (+10 -> 47 total) */
      {"performance-noexcept-move-constructor", 2, false, nullptr},
      {"performance-noexcept-destructor", 2, false, nullptr},
      {"performance-noexcept-swap", 2, false, nullptr},
      {"performance-no-int-to-ptr", 2, false, nullptr},
      {"misc-unconventional-assign-operator", 2, false, nullptr},
      {"misc-no-recursion", 2, false, nullptr},
      {"misc-throw-by-value-catch-by-reference", 2, false, nullptr},
      {"google-default-arguments", 2, false, nullptr},
      {"bugprone-easily-swappable-parameters", 2, false, nullptr},
      {"modernize-use-nodiscard", 2, false, nullptr},

      /* Standard clang-tidy check aliases */
      {"hicpp-braces-around-statements", 1, true, "readability-braces-around-statements"},
      {"google-readability-braces-around-statements", 1, true, "readability-braces-around-statements"},
      {"hicpp-use-nullptr", 1, true, "modernize-use-nullptr"},
      {"hicpp-deprecated-headers", 1, true, "modernize-deprecated-headers"},
      {"hicpp-avoid-c-arrays", 1, false, "modernize-avoid-c-arrays"},
      {"cppcoreguidelines-avoid-c-arrays", 1, false, "modernize-avoid-c-arrays"},
      {"hicpp-avoid-goto", 1, false, "cppcoreguidelines-avoid-goto"},
      {"hicpp-uppercase-literal-suffix", 1, true, "readability-uppercase-literal-suffix"},
      {"cert-dcl16-c", 1, true, "readability-uppercase-literal-suffix"},
      {"hicpp-no-malloc", 1, false, "cppcoreguidelines-no-malloc"},
      {"hicpp-vararg", 2, false, "cppcoreguidelines-pro-type-vararg"},
      {"hicpp-use-auto", 1, false, "modernize-use-auto"},
      {"hicpp-use-emplace", 2, false, "modernize-use-emplace"},
      {"cppcoreguidelines-avoid-magic-numbers", 1, false, "readability-magic-numbers"},
      {"llvm-else-after-return", 1, false, "readability-else-after-return"},
      {"misc-misleading-indentation", 1, false, "readability-misleading-indentation"},
      {"cert-dcl03-c", 1, false, "misc-static-assert"},
      {"hicpp-use-override", 2, true, "modernize-use-override"},
      {"cppcoreguidelines-explicit-virtual-functions", 2, true, "modernize-use-override"},
      {"hicpp-use-equals-default", 2, false, "modernize-use-equals-default"},
      {"hicpp-use-equals-delete", 2, false, "modernize-use-equals-delete"},
      {"hicpp-explicit-conversions", 2, false, "google-explicit-constructor"},
      {"hicpp-special-member-functions", 2, false, "cppcoreguidelines-special-member-functions"},
      {"hicpp-move-const-arg", 2, false, "performance-move-const-arg"},
      {"cppcoreguidelines-narrowing-conversions", 2, false, "bugprone-narrowing-conversions"},
      {"cert-str34-c", 2, false, "bugprone-signed-char-misuse"},
      {"cert-dcl21-cpp", 2, false, "readability-const-return-type"},
      /* Wave 3 exact upstream aliases (+9 -> 37 aliases, 159 total check names) */
      {"cert-dcl51-cpp", 1, false, "bugprone-reserved-identifier"},
      {"cert-dcl37-c", 1, false, "bugprone-reserved-identifier"},
      {"cert-pos44-c", 1, false, "bugprone-bad-signal-to-kill-thread"},
      {"cert-oop57-cpp", 1, false, "bugprone-raw-memory-call-on-non-trivial-type"},
      {"hicpp-named-parameter", 1, false, "readability-named-parameter"},
      {"hicpp-static-assert", 1, false, "misc-static-assert"},
      {"cert-dcl03-c-static-assert", 1, false, "misc-static-assert"},
      {"google-runtime-operator", 2, false, nullptr},
      /* Wave 4 exact upstream aliases (+13 -> 50 aliases, 222 total check names) */
      {"google-readability-function-size", 1, false, "readability-function-size"},
      {"hicpp-function-size", 1, false, "readability-function-size"},
      {"hicpp-use-noexcept", 1, true, "modernize-use-noexcept"},
      {"hicpp-noexcept-move", 2, false, "performance-noexcept-move-constructor"},
      {"hicpp-new-delete-operators", 1, false, "misc-new-delete-overloads"},
      {"hicpp-undelegated-constructor", 2, false, "bugprone-undelegated-constructor"},
      {"cert-oop54-cpp", 1, false, "bugprone-unhandled-self-assignment"},
      {"cert-dcl50-cpp", 1, false, "modernize-avoid-variadic-functions"},
      {"cert-dcl59-cpp", 1, false, "google-build-namespaces"},
      {"cert-sig30-c", 1, false, "bugprone-signal-handler"},
      {"cppcoreguidelines-noexcept-move-operations", 2, false, "performance-noexcept-move-constructor"},
      {"cppcoreguidelines-noexcept-destructor", 2, false, "performance-noexcept-destructor"},
      {"cppcoreguidelines-noexcept-swap", 2, false, "performance-noexcept-swap"},
      /* Wave 5 */
      {"readability-avoid-nested-conditional-operator", 1, false, nullptr},
      {"readability-avoid-unconditional-preprocessor-if", 1, false, nullptr},
      {"readability-avoid-return-with-void-value", 1, false, nullptr},
      {"readability-misplaced-array-index", 1, false, nullptr},
      {"readability-simplify-subscript-expr", 1, false, nullptr},
      {"readability-uniqueptr-delete-release", 1, false, nullptr},
      {"misc-unused-alias-decls", 1, false, nullptr},
      {"misc-non-copyable-objects", 1, false, nullptr},
      {"misc-misleading-bidirectional", 1, false, nullptr},
      {"bugprone-suspicious-realloc-usage", 1, false, nullptr},
      {"bugprone-string-literal-with-embedded-nul", 1, false, nullptr},
      {"bugprone-unique-ptr-array-mismatch", 1, false, nullptr},
      {"bugprone-shared-ptr-array-mismatch", 1, false, nullptr},
      {"bugprone-misplaced-operator-in-strlen-in-alloc", 1, false, nullptr},
      {"bugprone-misplaced-pointer-arithmetic-in-alloc", 1, false, nullptr},
      {"bugprone-unsafe-functions", 1, false, nullptr},
      {"cert-err52-cpp", 1, false, nullptr},
      {"cert-dcl58-cpp", 1, false, nullptr},
      {"cppcoreguidelines-avoid-capturing-lambda-coroutines", 1, false, nullptr},
      {"google-readability-namespace-comments", 1, true, nullptr},
      {"google-readability-avoid-underscore-in-googletest-name", 1, false, nullptr},
      {"google-upgrade-googletest-case", 1, false, nullptr},
      {"cppcoreguidelines-avoid-const-or-ref-data-members", 2, false, nullptr},
      {"cert-err09-cpp", 2, false, "misc-throw-by-value-catch-by-reference"},
      {"cert-err61-cpp", 2, false, "misc-throw-by-value-catch-by-reference"},
      {"cert-dcl54-cpp", 1, false, "misc-new-delete-overloads"},
      {"cert-msc30-c", 1, false, "cert-msc50-cpp"},
      {"cert-msc32-c", 2, false, "cert-msc51-cpp"},
      {"cert-msc54-cpp", 1, false, "bugprone-signal-handler"},
      {"cert-exp42-c", 2, false, "bugprone-suspicious-memory-comparison"},
      {"cert-flp37-c", 2, false, "bugprone-suspicious-memory-comparison"},
      {"cert-msc24-c", 1, false, "bugprone-unsafe-functions"},
      {"cert-msc33-c", 1, false, "bugprone-unsafe-functions"},
      {"cert-fio38-c", 1, false, "misc-non-copyable-objects"},
      {"cppcoreguidelines-c-copy-assignment-signature", 2, false, "misc-unconventional-assign-operator"},
      {"cppcoreguidelines-macro-to-enum", 1, false, "modernize-macro-to-enum"},
      {"cppcoreguidelines-non-private-member-variables-in-classes", 2, false, "misc-non-private-member-variables-in-classes"},
      /* Wave 6 */
      {"portability-std-allocator-const", 1, false, nullptr},
      {"concurrency-mt-unsafe", 1, false, nullptr},
      {"concurrency-thread-canceltype-asynchronous", 1, false, nullptr},
      {"readability-static-definition-in-anonymous-namespace", 1, false, nullptr},
      {"bugprone-parent-virtual-call", 2, false, nullptr},
      {"cppcoreguidelines-pro-type-union-access", 2, false, nullptr},
      {"cppcoreguidelines-pro-bounds-pointer-arithmetic", 2, false, nullptr},
      {"cppcoreguidelines-pro-bounds-array-to-pointer-decay", 2, false, nullptr},
      {"cppcoreguidelines-pro-bounds-constant-array-index", 2, false, nullptr},
      {"hicpp-signed-bitwise", 2, false, nullptr},
      {"hicpp-exception-baseclass", 2, false, nullptr},
      {"cppcoreguidelines-pro-type-static-cast-downcast", 2, false, nullptr},
      {"performance-move-constructor-init", 2, false, nullptr},
      {"cppcoreguidelines-pro-type-member-init", 2, false, nullptr},
      {"modernize-use-default-member-init", 2, false, nullptr},
      {"readability-redundant-member-init", 2, false, nullptr},
      {"cert-pos47-c", 1, false, "concurrency-thread-canceltype-asynchronous"},
      {"hicpp-no-array-decay", 2, false, "cppcoreguidelines-pro-bounds-array-to-pointer-decay"},
      {"cert-oop11-cpp", 2, false, "performance-move-constructor-init"},
      {"hicpp-member-init", 2, false, "cppcoreguidelines-pro-type-member-init"},
      {"cppcoreguidelines-use-default-member-init", 2, false, "modernize-use-default-member-init"},
      {"llvm-qualified-auto", 2, false, "readability-qualified-auto"},
      /* Wave 7: names new or renamed in clang-tidy 23 */
      {"misc-predictable-rand", 1, false, "cert-msc50-cpp"},
      {"bugprone-random-generator-seed", 2, false, "cert-msc51-cpp"},
      {"bugprone-command-processor", 1, false, "cert-env33-c"},
      {"bugprone-float-loop-counter", 1, false, "cert-flp30-c"},
      {"bugprone-std-namespace-modification", 1, false, "cert-dcl58-cpp"},
      {"modernize-avoid-setjmp-longjmp", 1, false, "cert-err52-cpp"},
      {"bugprone-signed-bitwise", 2, false, "hicpp-signed-bitwise"},
      {"bugprone-std-exception-baseclass", 2, false, "hicpp-exception-baseclass"},
      {"misc-explicit-constructor", 2, false, "google-explicit-constructor"},
      {"cppcoreguidelines-explicit-constructor", 2, false, "google-explicit-constructor"},
      {"modernize-avoid-c-style-cast", 1, false, "google-readability-casting"},
      {"bugprone-assignment-in-selection-statement", 2, false, nullptr},
      {"cert-exp45-c", 2, false, "bugprone-assignment-in-selection-statement"},
      {"cert-arr39-c", 2, false, nullptr},
      {"performance-prefer-single-char-overloads", 1, false, "performance-faster-string-find"},
      {"cert-int09-c", 1, false, "readability-enum-initial-value"},
      {"portability-avoid-pragma-once", 1, false, nullptr},
      {"portability-no-assembler", 1, false, nullptr},
      {"modernize-avoid-variadic-functions", 1, false, nullptr},
      {"cppcoreguidelines-use-enum-class", 1, false, nullptr},
      {"readability-enum-initial-value", 1, false, nullptr},
      {"readability-trailing-comma", 1, false, nullptr},
      {"readability-use-concise-preprocessor-directives", 1, false, nullptr},
      {"readability-redundant-lambda-parameter-list", 1, false, nullptr},
      {"google-runtime-float", 1, false, nullptr},
      {"readability-redundant-parentheses", 1, false, nullptr},
      {"readability-redundant-nested-if", 1, false, nullptr},
      {"readability-inconsistent-ifelse-braces", 1, false, nullptr},
      {"readability-redundant-declaration", 1, false, nullptr},
      {"misc-misplaced-const", 1, false, nullptr},
      {"readability-math-missing-parentheses", 2, false, nullptr},
      {"misc-multiple-inheritance", 2, false, nullptr},
      {"bugprone-derived-method-shadowing-base-method", 2, false, nullptr},
      {"misc-override-with-different-visibility", 2, false, nullptr},
      {"modernize-use-integer-sign-comparison", 2, false, nullptr},
      {"bugprone-unused-raii", 2, false, nullptr},
      {"readability-identifier-length", 2, false, nullptr},
      {"modernize-use-trailing-return-type", 2, false, nullptr},
      /* Wave 8 */
      {"bugprone-sizeof-container", 1, false, nullptr},
      {"android-cloexec-accept", 1, false, nullptr},
      {"android-cloexec-accept4", 2, false, nullptr},
      {"android-cloexec-creat", 1, false, nullptr},
      {"android-cloexec-dup", 1, false, nullptr},
      {"android-cloexec-epoll-create", 1, false, nullptr},
      {"android-cloexec-epoll-create1", 2, false, nullptr},
      {"android-cloexec-fopen", 1, false, nullptr},
      {"android-cloexec-inotify-init", 1, false, nullptr},
      {"android-cloexec-inotify-init1", 2, false, nullptr},
      {"android-cloexec-memfd-create", 2, false, nullptr},
      {"android-cloexec-open", 2, false, nullptr},
      {"android-cloexec-pipe", 1, false, nullptr},
      {"android-cloexec-pipe2", 2, false, nullptr},
      {"android-cloexec-socket", 2, false, nullptr},
      {"fuchsia-virtual-inheritance", 1, false, nullptr},
      {"fuchsia-overloaded-operator", 1, false, nullptr},
      {"fuchsia-default-arguments-declarations", 1, false, nullptr},
      {"bugprone-use-after-move", 1, false, nullptr},
      {"readability-trivial-switch", 1, false, nullptr},
      {"readability-inconsistent-declaration-parameter-name", 1, false, nullptr},
      {"readability-function-cognitive-complexity", 1, false, nullptr},
      {"bugprone-incorrect-enable-if", 1, false, nullptr},
      {"cppcoreguidelines-no-suspend-with-lock", 1, false, nullptr},
      {"cppcoreguidelines-avoid-reference-coroutine-parameters", 1, false, nullptr},
      {"modernize-use-ranges", 1, false, nullptr},
      {"performance-trivially-destructible", 1, false, nullptr},
      {"misc-anonymous-namespace-in-header", 1, false, nullptr},
      {"misc-misleading-identifier", 1, false, nullptr},
      {"bugprone-copy-constructor-mutates-argument", 1, false, nullptr},
      {"bugprone-non-zero-enum-to-bool-conversion", 2, false, nullptr},
      {"bugprone-undefined-memory-manipulation", 2, false, nullptr},
      {"fuchsia-statically-constructed-objects", 2, false, nullptr},
      {"bugprone-throwing-static-initialization", 2, false, nullptr},
      {"cert-err58-cpp", 2, false, "bugprone-throwing-static-initialization"},
      {"cert-oop58-cpp", 1, false, "bugprone-copy-constructor-mutates-argument"},
      {"hicpp-invalid-access-moved", 1, false, "bugprone-use-after-move"},
      {"fuchsia-multiple-inheritance", 2, false, "misc-multiple-inheritance"},
      {"llvm-namespace-comment", 1, false, "google-readability-namespace-comments"},
      /* Wave 9 */
      {"bugprone-exception-escape", 1, false, nullptr},
      {"cppcoreguidelines-avoid-const-bool-pointers", 1, false, nullptr},
  };
  return kChecks;
}

const std::vector<CheckInfo> &all_checks() {
  static const std::vector<CheckInfo> kAll = [] {
    std::vector<CheckInfo> all = builtin_checks();
    for (const Extension &e : extensions()) all.insert(all.end(), e.checks.begin(), e.checks.end());
    return all;
  }();
  return kAll;
}

static std::string trim(const std::string &s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
  return s.substr(a, b - a);
}

void CheckFilter::add_rules(const std::string &glob_list) {
  size_t pos = 0;
  while (pos <= glob_list.size()) {
    size_t comma = glob_list.find(',', pos);
    std::string item =
        (comma == std::string::npos) ? glob_list.substr(pos) : glob_list.substr(pos, comma - pos);
    item = trim(item);
    if (!item.empty()) {
      Rule r;
      if (item[0] == '-') {
        r.enable = false;
        r.pattern = item.substr(1);
      } else {
        r.enable = true;
        r.pattern = item;
      }
      if (!r.pattern.empty()) {
        rules_.push_back(std::move(r));
        answers_[0].clear();
        answers_[1].clear();
      }
    }
    if (comma == std::string::npos) break;
    pos = comma + 1;
  }
}

/* Style checks that would drown a run that names no checks. */
static bool is_opt_in(const std::string &name) {
  for (const Extension &e : extensions()) {
    for (const char *n : e.opt_in) {
      if (name == n) return true;
    }
  }
  return name == "readability-identifier-length" || name == "modernize-use-trailing-return-type" ||
         name == "modernize-use-ranges" || /* C++20 only */
         name.compare(0, 8, "fuchsia-") == 0 || name.compare(0, 8, "android-") == 0;
}

static bool renames(const std::string &name) {
  for (const Extension &e : extensions()) {
    for (const char *n : e.renames) {
      if (name == n) return true;
    }
  }
  static const char *const kNames[] = {
      "misc-predictable-rand", "bugprone-random-generator-seed", "bugprone-command-processor",
      "bugprone-float-loop-counter", "bugprone-std-namespace-modification",
      "modernize-avoid-setjmp-longjmp", "bugprone-signed-bitwise", "bugprone-std-exception-baseclass",
      "misc-explicit-constructor", "cppcoreguidelines-explicit-constructor",
      "modernize-avoid-c-style-cast", "bugprone-assignment-in-selection-statement",
      "performance-prefer-single-char-overloads", "cert-err58-cpp", "cert-oop58-cpp",
      "hicpp-invalid-access-moved", "fuchsia-multiple-inheritance", "llvm-namespace-comment", "llvm-qualified-auto",
      "cppcoreguidelines-non-private-member-variables-in-classes"};
  for (const char *n : kNames) {
    if (name == n) return true;
  }
  return false;
}

/* Names clang-tidy 23 does not have, and aliases whose diagnostics are not the check's own (other
   options, or another check upstream): none of these joins the `[a,b]` list of a diagnostic. */
static bool joins(const std::string &name) {
  if (name.compare(0, 6, "hicpp-") == 0) return false;
  static const char *const kNever[] = {
      "misc-misleading-indentation", "cert-dcl21-cpp", "cert-dcl03-c-static-assert", "cert-dcl03-c",
      "cert-arr39-c", "cert-err33-c", "llvm-namespace-comment"};
  for (const char *n : kNever) {
    if (name == n) return false;
  }
  return true;
}

std::vector<std::string> CheckFilter::reported_names(const std::string &check) const {
  std::vector<std::string> names;
  auto named = [&](const std::string &name) {
    bool state = false;
    for (const auto &r : rules_) {
      if (glob_match(r.pattern, name)) state = r.enable;
    }
    return state;
  };
  if (rules_.empty()) return {check};
  /* These two are hicpp names upstream only under the other spelling. */
  const bool primary = named(check) && check != "hicpp-signed-bitwise" && check != "hicpp-exception-baseclass";
  if (primary) names.push_back(check);
  for (const auto &ci : all_checks()) {
    if (ci.alias_of == nullptr || check != ci.alias_of || !named(ci.name)) continue;
    const std::string name = ci.name;
    /* Alone, these two keep the check's own name, as they did before. */
    if (!primary && (name == "cert-dcl16-c" || name == "cert-dcl59-cpp")) continue;
    if (joins(name) || (!primary && renames(name))) names.push_back(name);
  }
  if (names.empty()) return {check};
  std::sort(names.begin(), names.end());
  return names;
}

std::string CheckFilter::reported_name(const std::string &check) const {
  auto named = [&](const std::string &name) {
    bool state = false;
    for (const auto &r : rules_) {
      if (glob_match(r.pattern, name)) state = r.enable;
    }
    return state;
  };
  if (rules_.empty() || named(check)) return check;
  for (const auto &ci : all_checks()) {
    /* Only the clang-tidy 23 names; older aliases keep reporting the check's own name. */
    if (ci.alias_of != nullptr && check == ci.alias_of && renames(ci.name) && named(ci.name)) {
      return ci.name;
    }
  }
  return check;
}

bool CheckFilter::is_enabled(const std::string &check_name, bool default_state) const {
  if (is_opt_in(check_name)) default_state = false;
  const auto known = answers_[default_state].find(check_name);
  if (known != answers_[default_state].end()) return known->second;
  const bool answer = evaluate(check_name, default_state);
  answers_[default_state].emplace(check_name, answer);
  return answer;
}

bool CheckFilter::evaluate(const std::string &check_name, bool default_state) const {
  auto eval_direct = [&](const std::string &name, bool def) {
    bool state = def;
    for (const auto &r : rules_) {
      if (glob_match(r.pattern, name)) {
        state = r.enable;
      }
    }
    return state;
  };
  if (eval_direct(check_name, default_state)) return true;
  if (rules_.empty()) return false;
  for (const auto &ci : all_checks()) {
    if (ci.alias_of != nullptr && check_name == ci.alias_of) {
      if (eval_direct(ci.name, false)) return true;
    }
  }
  return false;
}

static bool file_exists(const std::string &p) {
  struct stat st;
  return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

static bool dir_exists(const std::string &p) {
  struct stat st;
  return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

static std::string canonical_path(const std::string &p) {
  char buf[PATH_MAX];
  if (realpath(p.c_str(), buf) != nullptr) {
    return std::string(buf);
  }
  return p;
}

static std::string dirname_of(const std::string &p) {
  size_t pos = p.find_last_of('/');
  if (pos == std::string::npos) return ".";
  if (pos == 0) return "/";
  return p.substr(0, pos);
}

static bool yaml_bool(const std::string &v) {
  return v == "true" || v == "True" || v == "TRUE" || v == "yes" || v == "on" || v == "1";
}

static std::vector<std::string> yaml_strings(const yaml::Node &n) {
  std::vector<std::string> out;
  for (const auto &item : n.items) out.push_back(item.value);
  return out;
}

/* A `Checks`-like value: a string or a list of globs. */
static std::string yaml_globs(const yaml::Node &n) {
  if (n.kind != yaml::Node::Seq) return trim(n.value);
  std::string out;
  for (const auto &item : n.items) out += (out.empty() ? "" : ",") + item.value;
  return out;
}

bool parse_clang_tidy_config(const std::string &text, const std::string &source, bool strict,
                             ClangTidyConfig &cfg, std::string &error) {
  yaml::Node root;
  if (!yaml::parse(text, root) || (root.kind != yaml::Node::Map && root.kind != yaml::Node::Null)) {
    error = source + ": error: invalid configuration";
    return false;
  }
  cfg.found = true;
  for (const auto &e : root.entries) {
    const std::string &key = e.first;
    const yaml::Node &v = e.second;
    if (key == "Checks") {
      cfg.checks = yaml_globs(v);
      cfg.check_sources.emplace_back(source, cfg.checks);
    } else if (key == "WarningsAsErrors") {
      cfg.warnings_as_errors = yaml_globs(v);
    } else if (key == "HeaderFilterRegex") {
      cfg.header_filter = v.value;
    } else if (key == "ExcludeHeaderFilterRegex") {
      cfg.exclude_header_filter = v.value;
    } else if (key == "FormatStyle") {
      cfg.format_style = v.value;
    } else if (key == "User") {
      cfg.user = v.value;
    } else if (key == "SystemHeaders") {
      cfg.system_headers = yaml_bool(v.value);
    } else if (key == "UseColor") {
      cfg.use_color = yaml_bool(v.value);
    } else if (key == "InheritParentConfig") {
      cfg.inherit_parent = yaml_bool(v.value);
    } else if (key == "ExtraArgs") {
      cfg.extra_args = yaml_strings(v);
    } else if (key == "ExtraArgsBefore") {
      cfg.extra_args_before = yaml_strings(v);
    } else if (key == "RemovedArgs") {
      cfg.removed_args = yaml_strings(v);
    } else if (key == "CheckOptions") {
      if (v.kind == yaml::Node::Seq) { /* the old `- key: k` / `value: v` form */
        for (const auto &item : v.items) {
          const yaml::Node *k = item.get("key"), *val = item.get("value");
          if (k != nullptr && val != nullptr) cfg.options[k->value] = val->value;
        }
      } else {
        for (const auto &o : v.entries) cfg.options[o.first] = o.second.value;
      }
    } else if (key != "HeaderFileExtensions" && key != "ImplementationFileExtensions" &&
               key != "AnalyzeTemporaryDtors" && key != "CustomChecks") {
      if (strict) {
        error = source + ": error: unknown key '" + key + "'";
        return false;
      }
      error += source + ": warning: unknown key '" + key + "'\n";
    }
  }
  return true;
}

/* `over` on top of `base`: globs are appended, everything else set in `over` wins. */
static ClangTidyConfig merge_config(ClangTidyConfig base, const ClangTidyConfig &over) {
  auto append = [](std::string &a, const std::string &b) {
    if (!b.empty()) a += (a.empty() ? "" : ",") + b;
  };
  auto extend = [](std::vector<std::string> &a, const std::vector<std::string> &b) {
    a.insert(a.end(), b.begin(), b.end());
  };
  auto take = [](auto &a, const auto &b) {
    if (b) a = b;
  };
  append(base.checks, over.checks);
  append(base.warnings_as_errors, over.warnings_as_errors);
  take(base.header_filter, over.header_filter);
  take(base.exclude_header_filter, over.exclude_header_filter);
  take(base.format_style, over.format_style);
  take(base.user, over.user);
  take(base.system_headers, over.system_headers);
  take(base.use_color, over.use_color);
  extend(base.extra_args, over.extra_args);
  extend(base.extra_args_before, over.extra_args_before);
  extend(base.removed_args, over.removed_args);
  for (const auto &o : over.options) base.options[o.first] = o.second;
  base.check_sources.insert(base.check_sources.end(), over.check_sources.begin(), over.check_sources.end());
  base.inherit_parent = over.inherit_parent;
  base.found = true;
  return base;
}

ClangTidyConfig discover_clang_tidy_config(const std::string &file_path) {
  std::string path = canonical_path(file_path);
  if (path == file_path && !path.empty() && path[0] != '/') path = canonical_path(".") + "/" + path;
  std::string dir = dirname_of(path);
  std::vector<ClangTidyConfig> chain; /* nearest first */
  for (int depth = 0; depth < 64; ++depth) {
    const std::string candidate = (dir == "/") ? "/.clang-tidy" : (dir + "/.clang-tidy");
    if (file_exists(candidate)) {
      std::ifstream in(candidate, std::ios::binary);
      std::ostringstream ss;
      ss << in.rdbuf();
      ClangTidyConfig cfg;
      std::string error;
      /* As clang-tidy: a file with an unknown key is not used at all, and the
         search goes on to the parent. */
      if (in && parse_clang_tidy_config(ss.str(), candidate, true, cfg, error)) {
        chain.push_back(cfg);
        if (!cfg.inherit_parent) break;
      } else {
        std::cerr << error << (error.empty() ? "edg-tidy: error: cannot parse " + candidate : "\nError parsing " + candidate + ": Invalid argument")
                  << "\n";
      }
    }
    const std::string parent = dirname_of(dir);
    if (dir == "/" || dir == "." || dir.empty() || parent == dir) break;
    dir = parent;
  }
  ClangTidyConfig cfg;
  for (size_t i = chain.size(); i-- > 0;) cfg = merge_config(cfg, chain[i]);
  return cfg;
}

static CheckOptionMap g_options;
static const CheckFilter *g_option_filter = nullptr;

void set_check_options(const CheckOptionMap &options, const CheckFilter &filter) {
  g_options = options;
  g_option_filter = &filter;
}

const std::string *find_option(const std::string &check, const std::string &name) {
  if (g_options.empty()) return nullptr;
  auto look = [&](const std::string &c) -> const std::string * {
    const auto it = g_options.find(c + "." + name);
    return it == g_options.end() ? nullptr : &it->second;
  };
  if (g_option_filter != nullptr) {
    const std::string shown = g_option_filter->reported_name(check);
    if (shown != check) {
      if (const std::string *v = look(shown)) return v;
    }
  }
  if (const std::string *v = look(check)) return v;
  for (const auto &ci : all_checks()) {
    if (ci.alias_of != nullptr && check == ci.alias_of) {
      if (const std::string *v = look(ci.name)) return v;
    }
  }
  /* clang-tidy also reads this one without a check's name. */
  if (name == "IncludeStyle") {
    const auto it = g_options.find(name);
    if (it != g_options.end()) return &it->second;
  }
  return nullptr;
}

std::vector<std::vector<std::string>> option_records(const std::string &check, const std::string &name) {
  std::vector<std::vector<std::string>> out;
  const std::string *value = find_option(check, name);
  if (value == nullptr) return out;
  std::vector<std::string> record(1);
  auto finish = [&]() {
    for (std::string &f : record) {
      const size_t a = f.find_first_not_of(" \t\r\n"), b = f.find_last_not_of(" \t\r\n");
      f = a == std::string::npos ? "" : f.substr(a, b - a + 1);
    }
    if (!record[0].empty()) out.push_back(record);
    record.assign(1, "");
  };
  for (const char c : *value) {
    if (c == ';') finish();
    else if (c == ',') record.emplace_back();
    else record.back() += c;
  }
  finish();
  return out;
}

bool names_any(const std::vector<std::string> &names, const std::string &qualified) {
  const std::string full = "::" + qualified;
  for (const std::string &n : names) {
    if (n.compare(0, 2, "::") == 0 ? full == n
        : full.size() > n.size() + 1 && full.compare(full.size() - n.size() - 2, std::string::npos, "::" + n) == 0) {
      return true;
    }
  }
  return false;
}

bool names_class(const std::vector<std::string> &classes, const std::string &simple) {
  for (const std::string &c : classes) {
    const size_t at = c.rfind("::");
    const std::string last = at == std::string::npos ? c : c.substr(at + 2);
    if (last == simple) return true;
    if (last == "basic_string" && (simple == "string" || simple == "wstring" || simple == "u8string" ||
                                   simple == "u16string" || simple == "u32string")) {
      return true;
    }
    if (last == "basic_string_view" && (simple == "string_view" || simple == "wstring_view" ||
                                        simple == "u8string_view" || simple == "u16string_view" ||
                                        simple == "u32string_view")) {
      return true;
    }
  }
  return false;
}

bool option_exact(const std::string &name, const std::string &option, bool def) {
  const auto it = g_options.find(name + "." + option);
  return it == g_options.end() ? def : yaml_bool(it->second);
}

std::string option_string(const std::string &check, const std::string &name, const std::string &def) {
  const std::string *v = find_option(check, name);
  return v ? *v : def;
}

long long option_int(const std::string &check, const std::string &name, long long def) {
  const std::string *v = find_option(check, name);
  if (v == nullptr) return def;
  if (*v == "none") return -1;
  char *end = nullptr;
  const long long n = std::strtoll(v->c_str(), &end, 10);
  return end == v->c_str() ? def : n;
}

bool option_bool(const std::string &check, const std::string &name, bool def) {
  const std::string *v = find_option(check, name);
  return v ? yaml_bool(*v) : def;
}

std::vector<std::string> option_list(const std::string &check, const std::string &name,
                                     const std::string &def) {
  const std::string v = option_string(check, name, def);
  std::vector<std::string> out;
  size_t pos = 0;
  while (pos <= v.size()) {
    size_t end = v.find_first_of(";,", pos);
    if (end == std::string::npos) end = v.size();
    const std::string item = trim(v.substr(pos, end - pos));
    if (!item.empty()) out.push_back(item);
    pos = end + 1;
  }
  return out;
}

namespace {

/* readability-identifier-naming has the same options for every kind. */
std::vector<KnownOption> with_naming_options(std::vector<KnownOption> options) {
  static const char *const kinds[] = {
      "AbstractClass", "Class", "ClassConstant", "ClassMember", "ClassMethod", "Concept", "Constant",
      "ConstantMember", "ConstantParameter", "ConstantPointerParameter", "ConstexprFunction",
      "ConstexprMethod", "ConstexprVariable", "Enum", "EnumConstant", "Function", "GlobalConstant",
      "GlobalConstantPointer", "GlobalFunction", "GlobalPointer", "GlobalVariable", "InlineNamespace",
      "LocalConstant", "LocalConstantPointer", "LocalPointer", "LocalVariable", "MacroDefinition",
      "Member", "Method", "Namespace", "Parameter", "ParameterPack", "PointerParameter", "PrivateMember",
      "PrivateMethod", "ProtectedMember", "ProtectedMethod", "PublicMember", "PublicMethod",
      "ScopedEnum", "ScopedEnumConstant", "StaticConstant", "StaticVariable", "Struct",
      "TemplateParameter", "TemplateTemplateParameter", "TypeAlias", "TypeTemplateParameter",
      "Typedef", "Union", "ValueTemplateParameter", "Variable", "VirtualMethod"};
  static std::vector<std::string> names = [] {
    std::vector<std::string> v;
    for (const char *k : kinds) {
      for (const char *part : {"Case", "Prefix", "Suffix", "IgnoredRegexp"}) v.push_back(std::string(k) + part);
    }
    return v;
  }();
  for (const std::string &n : names) options.push_back({"readability-identifier-naming", n.c_str(), "none"});
  return options;
}

}  // namespace

const std::vector<KnownOption> &known_options() {
  static const std::vector<KnownOption> kOptions = with_naming_options({
      {"bugprone-raw-memory-call-on-non-trivial-type", "MemCmpNames", ""},
      {"misc-coroutine-hostile-raii", "AllowedAwaitablesList", ""},
      {"misc-coroutine-hostile-raii", "AllowedCallees", ""},
      {"performance-unnecessary-value-param", "IncludeStyle", "llvm"},
      {"modernize-pass-by-value", "IncludeStyle", "llvm"},
      {"cppcoreguidelines-init-variables", "IncludeStyle", "llvm"},
      {"modernize-min-max-use-initializer-list", "IncludeStyle", "llvm"},
      {"modernize-make-unique", "IncludeStyle", "llvm"},
      {"modernize-make-shared", "IncludeStyle", "llvm"},
      {"boost-use-ranges", "IncludeStyle", "llvm"},
      {"readability-use-std-min-max", "IncludeStyle", "llvm"},
      {"modernize-avoid-bind", "PermissiveParameterList", "false"},
      {"modernize-use-std-numbers", "IncludeStyle", "llvm"},
      {"modernize-replace-auto-ptr", "IncludeStyle", "llvm"},
      {"modernize-replace-random-shuffle", "IncludeStyle", "llvm"},
      {"misc-uniqueptr-reset-release", "IncludeStyle", "llvm"},
      {"cppcoreguidelines-pro-bounds-constant-array-index", "IncludeStyle", "llvm"},
      {"cppcoreguidelines-pro-bounds-constant-array-index", "GslHeader", ""},
      {"modernize-use-std-format", "IncludeStyle", "llvm"},
      {"modernize-use-std-format", "FormatHeader", "<format>"},
      {"modernize-use-std-format", "StrictMode", "false"},
      {"modernize-use-std-print", "IncludeStyle", "llvm"},
      {"modernize-use-std-print", "PrintHeader", "<print>"},
      {"modernize-use-std-print", "StrictMode", "false"},
      {"modernize-use-integer-sign-comparison", "IncludeStyle", "llvm"},
      {"modernize-use-integer-sign-comparison", "EnableQtSupport", "false"},
      {"abseil-string-find-startswith", "StringLikeClasses", "::std::basic_string;::std::basic_string_view"},
      {"abseil-string-find-startswith", "IncludeStyle", "llvm"},
      {"abseil-string-find-startswith", "AbseilStringsMatchHeader", "absl/strings/match.h"},
      {"abseil-string-find-str-contains", "StringLikeClasses", "::std::basic_string;::std::basic_string_view;::absl::string_view"},
      {"abseil-string-find-str-contains", "IncludeStyle", "llvm"},
      {"abseil-string-find-str-contains", "AbseilStringsMatchHeader", "absl/strings/match.h"},
      {"readability-function-size", "IgnoreMacros", "true"},
      {"bugprone-suspicious-enum-usage", "StrictMode", "false"},
      {"modernize-use-override", "IgnoreTemplateInstantiations", "false"},
      {"cppcoreguidelines-pro-bounds-avoid-unchecked-container-access", "ExcludeClasses", "::std::map;::std::unordered_map;::std::flat_map"},
      {"cppcoreguidelines-pro-bounds-avoid-unchecked-container-access", "FixMode", "none"},
      {"cppcoreguidelines-pro-bounds-avoid-unchecked-container-access", "FixFunction", "gsl::at"},
      {"cppcoreguidelines-pro-bounds-avoid-unchecked-container-access", "FixFunctionEmptyArgs", "gsl::at"},
      {"modernize-use-designated-initializers", "RestrictToPODTypes", "false"},
      {"modernize-use-designated-initializers", "StrictCppStandardCompliance", "true"},
      {"portability-simd-intrinsics", "Suggest", "false"},
      {"portability-simd-intrinsics", "Std", ""},
      {"modernize-deprecated-headers", "CheckHeaderFile", "false"},
      {"bugprone-raw-memory-call-on-non-trivial-type", "MemCpyNames", ""},
      {"bugprone-raw-memory-call-on-non-trivial-type", "MemSetNames", ""},
      {"bugprone-narrowing-conversions", "WarnWithinTemplateInstantiation", "false"},
      {"altera-struct-pack-align", "MaxConfiguredAlignment", "128"},
      {"android-comparison-in-temp-failure-retry", "RetryMacros", "TEMP_FAILURE_RETRY"},
      {"bugprone-dangling-handle", "HandleClasses", "std::basic_string_view;std::experimental::basic_string_view;std::span"},
      {"bugprone-easily-swappable-parameters", "QualifiersMix", "false"},
      {"bugprone-narrowing-conversions", "PedanticMode", "false"},
      {"bugprone-string-constructor", "StringNames", "::std::basic_string;::std::basic_string_view"},
      {"bugprone-suspicious-memset-usage", "MemSetNames", ""},
      {"cppcoreguidelines-init-variables", "MathHeader", "<math.h>"},
      {"cppcoreguidelines-special-member-functions", "AllowImplicitlyDeletedCopyOrMove", "false"},
      {"llvm-prefer-static-over-anonymous-namespace", "AllowMemberFunctionsInClass", "true"},
      {"llvm-prefer-static-over-anonymous-namespace", "AllowVariableDeclarations", "true"},
      {"misc-const-correctness", "TransformReferences", "true"},
      {"misc-const-correctness", "TransformValues", "true"},
      {"modernize-use-designated-initializers", "IgnoreSingleElementAggregates", "true"},
      {"modernize-use-trailing-return-type", "TransformFunctions", "true"},
      {"modernize-use-trailing-return-type", "TransformLambdas", "all"},
      {"modernize-use-using", "IgnoreMacros", "true"},
      {"readability-function-size", "CountMemberInitAsStmt", "true"},
      {"readability-implicit-bool-conversion", "UseUpperCaseLiteralSuffix", "false"},
      {"readability-redundant-casting", "IgnoreTypeAliases", "false"},
      {"google-readability-todo", "Style", "Hyphen"},
      {"bugprone-signal-handler", "AsyncSafeFunctionSet", "POSIX"},
      {"altera-unroll-loops", "MaxLoopIterations", "100"},
      {"bugprone-reserved-identifier", "Invert", "false"},
      {"readability-redundant-qualified-alias", "OnlyNamespaceScope", "false"},
      {"readability-static-accessed-through-instance", "NameSpecifierNestingThreshold", "3"},
      {"readability-simplify-boolean-expr", "ChainedConditionalReturn", "false"},
      {"readability-simplify-boolean-expr", "ChainedConditionalAssignment", "false"},
      {"readability-simplify-boolean-expr", "SimplifyDeMorganRelaxed", "false"},
      {"modernize-min-max-use-initializer-list", "IgnoreNonTrivialTypes", "true"},
      {"modernize-min-max-use-initializer-list", "IgnoreTrivialTypesOfSizeAbove", "32"},
      {"modernize-pass-by-value", "ValuesOnly", "false"},
      {"modernize-use-auto", "RemoveStars", "false"},
      {"bugprone-unchecked-optional-access", "IgnoreValueCalls", "false"},
      {"modernize-use-transparent-functors", "SafeMode", "false"},
      {"bugprone-implicit-widening-of-multiplication-result", "IgnoreConstantIntExpr", "false"},
      {"performance-inefficient-string-concatenation", "StrictMode", "false"},
      {"modernize-loop-convert", "MinConfidence", "reasonable"},
      {"readability-const-return-type", "IgnoreMacros", "true"},
      {"fuchsia-temporary-objects", "Names", ""},
      {"portability-restrict-system-includes", "Includes", "*"},
      {"zircon-temporary-objects", "Names", ""},
      {"bugprone-easily-swappable-parameters", "MinimumLength", "2"},
      {"cppcoreguidelines-special-member-functions", "AllowMissingMoveFunctions", "false"},
      {"cppcoreguidelines-special-member-functions", "AllowMissingMoveFunctionsWhenCopyIsDeleted", "false"},
      {"cppcoreguidelines-special-member-functions", "AllowSoleDefaultDtor", "false"},
      {"google-readability-namespace-comments", "ShortNamespaceLines", "10"},
      {"google-readability-namespace-comments", "SpacesBeforeComments", "2"},
      {"modernize-use-nullptr", "NullMacros", "NULL"},
      {"readability-braces-around-statements", "ShortStatementLines", "0"},
      {"readability-function-cognitive-complexity", "Threshold", "25"},
      {"readability-function-size", "LineThreshold", "none"},
      {"readability-function-size", "ParameterThreshold", "none"},
      {"readability-function-size", "StatementThreshold", "800"},
      {"readability-identifier-length", "IgnoredExceptionVariableNames", "^[e]$"},
      {"readability-identifier-length", "IgnoredLoopCounterNames", "^[ijk_]$"},
      {"readability-identifier-length", "IgnoredParameterNames", "^[n]$"},
      {"readability-identifier-length", "IgnoredVariableNames", ""},
      {"readability-identifier-length", "MinimumExceptionNameLength", "2"},
      {"readability-identifier-length", "MinimumLoopCounterNameLength", "2"},
      {"readability-identifier-length", "MinimumParameterNameLength", "3"},
      {"readability-identifier-length", "MinimumVariableNameLength", "3"},
      {"readability-magic-numbers", "IgnorePowersOf2IntegerValues", "false"},
      {"readability-magic-numbers", "IgnoredFloatingPointValues", "1.0;100.0;"},
      {"readability-magic-numbers", "IgnoredIntegerValues", "1;2;3;4;"},
      {"readability-uppercase-literal-suffix", "NewSuffixes", ""},
      {"altera-single-work-item-barrier", "AOCVersion", "1600"},
      {"bugprone-argument-comment", "CommentBoolLiterals", "0"},
      {"bugprone-argument-comment", "CommentCharacterLiterals", "0"},
      {"bugprone-argument-comment", "CommentFloatLiterals", "0"},
      {"bugprone-argument-comment", "CommentIntegerLiterals", "0"},
      {"bugprone-argument-comment", "CommentNullPtrs", "0"},
      {"bugprone-argument-comment", "CommentStringLiterals", "0"},
      {"bugprone-argument-comment", "CommentTypedInitLists", "0"},
      {"modernize-use-emplace", "ContainersWithPushBack", "::std::vector;::std::list;::std::deque"},
      {"modernize-use-emplace", "ContainersWithPushFront", "::std::forward_list;::std::list;::std::deque"},
      {"modernize-use-emplace", "ContainersWithPush", "::std::stack;::std::queue;::std::priority_queue"},
      {"modernize-use-emplace", "SmartPointers", "::std::shared_ptr;::std::unique_ptr;::std::auto_ptr;::std::weak_ptr"},
      {"modernize-use-emplace", "TupleTypes", "::std::pair;::std::tuple"},
      {"modernize-use-emplace", "TupleMakeFunctions", "::std::make_pair;::std::make_tuple"},
      {"modernize-use-emplace", "IgnoreImplicitConstructors", "false"},
      {"modernize-use-emplace", "EmplacyFunctions", "vector::emplace_back;vector::emplace;deque::emplace;deque::emplace_front;deque::emplace_back;forward_list::emplace_after;forward_list::emplace_front;list::emplace;list::emplace_back;list::emplace_front;stack::emplace;queue::emplace;priority_queue::emplace"},
      {"readability-trailing-comma", "SingleLineCommaPolicy", "Remove"},
      {"readability-trailing-comma", "MultiLineCommaPolicy", "Append"},
      {"modernize-replace-disallow-copy-and-assign-macro", "MacroName", "DISALLOW_COPY_AND_ASSIGN"},
      {"modernize-raw-string-literal", "DelimiterStem", "lit"},
      {"modernize-use-scoped-lock", "WarnOnSingleLocks", "true"},
      {"modernize-use-scoped-lock", "WarnOnUsingAndTypedef", "true"},
      {"bugprone-signed-bitwise", "IgnorePositiveIntegerLiterals", "false"},
      {"hicpp-signed-bitwise", "IgnorePositiveIntegerLiterals", "false"},
      {"bugprone-random-generator-seed", "DisallowedSeedTypes", "time_t,std::time_t"},
      {"cert-msc32-c", "DisallowedSeedTypes", "time_t,std::time_t"},
      {"cert-msc51-cpp", "DisallowedSeedTypes", "time_t,std::time_t"},
      {"misc-use-internal-linkage", "AnalyzeFunctions", "true"},
      {"misc-use-internal-linkage", "AnalyzeTypes", "true"},
      {"misc-use-internal-linkage", "AnalyzeVariables", "true"},
      {"misc-use-internal-linkage", "FixMode", "UseStatic"},
      {"misc-override-with-different-visibility", "CheckDestructors", "false"},
      {"misc-override-with-different-visibility", "CheckOperators", "false"},
      {"misc-override-with-different-visibility", "DisallowedVisibilityChange", "any"},
      {"misc-override-with-different-visibility", "IgnoredFunctions", ""},
      {"bugprone-exception-escape", "CheckDestructors", "true"},
      {"bugprone-exception-escape", "CheckMain", "true"},
      {"bugprone-exception-escape", "CheckMoveMemberFunctions", "true"},
      {"bugprone-exception-escape", "CheckNothrowFunctions", "true"},
      {"bugprone-exception-escape", "CheckedSwapFunctions", "swap,iter_swap,iter_move"},
      {"bugprone-exception-escape", "FunctionsThatShouldNotThrow", ""},
      {"bugprone-exception-escape", "IgnoredExceptions", ""},
      {"bugprone-exception-escape", "TreatFunctionsWithoutSpecificationAsThrowing", "None"},
      {"bugprone-unsafe-to-allow-exceptions", "CheckedSwapFunctions", "swap;iter_swap;iter_move"},
      {"openmp-exception-escape", "IgnoredExceptions", ""},
      {"bugprone-sizeof-expression", "WarnOnSizeOfIntegerExpression", "false"},
      {"bugprone-sizeof-expression", "WarnOnSizeOfThis", "true"},
      {"bugprone-sizeof-expression", "WarnOnSizeOfCompareToConstant", "true"},
      {"bugprone-sizeof-expression", "WarnOnSizeOfInLoopTermination", "true"},
      {"bugprone-sizeof-expression", "WarnOnSizeOfPointerToAggregate", "true"},
      {"bugprone-sizeof-expression", "WarnOnSizeOfPointer", "false"},
      {"bugprone-sizeof-expression", "WarnOnOffsetDividedBySizeOf", "true"},
      {"cert-arr39-c", "WarnOnSizeOfConstant", "false"},
      {"cert-arr39-c", "WarnOnSizeOfIntegerExpression", "false"},
      {"cert-arr39-c", "WarnOnSizeOfThis", "false"},
      {"cert-arr39-c", "WarnOnSizeOfCompareToConstant", "false"},
      {"cert-arr39-c", "WarnOnSizeOfInLoopTermination", "true"},
      {"cert-arr39-c", "WarnOnSizeOfPointerToAggregate", "false"},
      {"cert-arr39-c", "WarnOnSizeOfPointer", "false"},
      {"cert-arr39-c", "WarnOnOffsetDividedBySizeOf", "true"},
      {"bugprone-invalid-enum-default-initialization", "IgnoredEnums", "::std::errc"},
      {"bugprone-misplaced-widening-cast", "CheckImplicitCasts", "false"},
      {"bugprone-missing-end-comparison", "ExtraAlgorithms", ""},
      {"bugprone-pointer-arithmetic-on-polymorphic-object", "IgnoreInheritedVirtualFunctions", "false"},
      {"bugprone-suspicious-stringview-data-usage", "StringViewTypes", "::std::basic_string_view;::llvm::StringRef"},
      {"bugprone-suspicious-stringview-data-usage", "AllowedCallees", ""},
      {"bugprone-optional-value-conversion", "OptionalTypes", "::std::optional;::absl::optional;::boost::optional"},
      {"bugprone-optional-value-conversion", "ValueMethods", "::value$;::get$"},
      {"bugprone-multi-level-implicit-pointer-conversion", "EnableInC", "true"},
      {"bugprone-argument-comment", "CommentAnonymousInitLists", "0"},
      {"bugprone-argument-comment", "CommentParenthesizedTemporaries", "0"},
      {"bugprone-argument-comment", "CommentUserDefinedLiterals", "0"},
      {"bugprone-argument-comment", "IgnoreSingleArgument", "0"},
      {"bugprone-argument-comment", "StrictMode", "0"},
      {"bugprone-easily-swappable-parameters", "IgnoredParameterNames", "\"\";iterator;Iterator;begin;Begin;end;End;first;First;last;Last;lhs;LHS;rhs;RHS"},
      {"bugprone-easily-swappable-parameters", "IgnoredParameterTypeSuffixes", "bool;Bool;_Bool;it;It;iterator;Iterator;inputit;InputIt;forwardit;ForwardIt;bidirit;BidirIt;constiterator;const_iterator;Const_Iterator;Constiterator;ConstIterator;RandomIt;randomit;random_iterator;ReverseIt;reverse_iterator;reverse_const_iterator;ConstReverseIterator;Const_Reverse_Iterator;const_reverse_iterator;Constreverseiterator;constreverseiterator"},
      {"bugprone-easily-swappable-parameters", "ModelImplicitConversions", "true"},
      {"bugprone-easily-swappable-parameters", "NamePrefixSuffixSilenceDissimilarityThreshold", "1"},
      {"bugprone-easily-swappable-parameters", "SuppressParametersUsedTogether", "true"},
      {"bugprone-narrowing-conversions", "IgnoreConversionFromTypes", ""},
      {"bugprone-narrowing-conversions", "WarnOnEquivalentBitWidth", "true"},
      {"bugprone-narrowing-conversions", "WarnOnFloatingPointNarrowingConversion", "true"},
      {"bugprone-narrowing-conversions", "WarnOnIntegerNarrowingConversion", "true"},
      {"bugprone-narrowing-conversions", "WarnOnIntegerToFloatingPointNarrowingConversion", "true"},
      {"bugprone-reserved-identifier", "AllowedIdentifiers", ""},
      {"bugprone-signed-char-misuse", "CharTypedefsToIgnore", ""},
      {"bugprone-signed-char-misuse", "DiagnoseSignedUnsignedCharComparisons", "true"},
      {"bugprone-sizeof-expression", "WarnOnSizeOfConstant", "true"},
      {"bugprone-too-small-loop-variable", "MagnitudeBitsUpperLimit", "16"},
      {"bugprone-unhandled-self-assignment", "WarnOnlyIfThisHasSuspiciousField", "true"},
      {"bugprone-unused-local-non-trivial-variable", "IncludeTypes", "::std::.*mutex;::std::future;::std::basic_string;::std::basic_regex;::std::basic_istringstream;::std::basic_stringstream;::std::bitset;::std::filesystem::path"},
      {"bugprone-unused-return-value", "AllowCastToVoid", "false"},
      {"bugprone-unused-return-value", "CheckedFunctions", "^::std::async$;^::std::launder$;^::std::remove$;^::std::remove_if$;^::std::unique$;^::std::unique_ptr::release$;^::std::basic_string::empty$;^::std::vector::empty$;^::std::back_inserter$;^::std::distance$;^::std::find$;^::std::find_if$;^::std::inserter$;^::std::lower_bound$;^::std::make_pair$;^::std::map::count$;^::std::map::find$;^::std::map::lower_bound$;^::std::multimap::equal_range$;^::std::multimap::upper_bound$;^::std::set::count$;^::std::set::find$;^::std::setfill$;^::std::setprecision$;^::std::setw$;^::std::upper_bound$;^::std::vector::at$;^::bsearch$;^::ferror$;^::feof$;^::isalnum$;^::isalpha$;^::isblank$;^::iscntrl$;^::isdigit$;^::isgraph$;^::islower$;^::isprint$;^::ispunct$;^::isspace$;^::isupper$;^::iswalnum$;^::iswprint$;^::iswspace$;^::isxdigit$;^::memchr$;^::memcmp$;^::strcmp$;^::strcoll$;^::strncmp$;^::strpbrk$;^::strrchr$;^::strspn$;^::strstr$;^::wcscmp$;^::access$;^::bind$;^::connect$;^::difftime$;^::dlsym$;^::fnmatch$;^::getaddrinfo$;^::getopt$;^::htonl$;^::htons$;^::iconv_open$;^::inet_addr$;^::isascii$;^::isatty$;^::mmap$;^::newlocale$;^::openat$;^::pathconf$;^::pthread_equal$;^::pthread_getspecific$;^::pthread_mutex_trylock$;^::readdir$;^::readlink$;^::recvmsg$;^::regexec$;^::scandir$;^::semget$;^::setjmp$;^::shm_open$;^::shmget$;^::sigismember$;^::strcasecmp$;^::strsignal$;^::ttyname$"},
      {"bugprone-unused-return-value", "CheckedReturnTypes", "^::std::error_code$;^::std::error_condition$;^::std::errc$;^::std::expected$;^::boost::system::error_code$"},
      {"cert-dcl16-c", "NewSuffixes", "L;LL;LU;LLU"},
      {"cert-dcl37-c", "AllowedIdentifiers", ""},
      {"cert-dcl51-cpp", "AllowedIdentifiers", ""},
      {"cert-err09-cpp", "CheckThrowTemporaries", "true"},
      {"cert-err09-cpp", "MaxSize", "18446744073709551615"},
      {"cert-err09-cpp", "WarnOnLargeObject", "false"},
      {"cert-err33-c", "AllowCastToVoid", "true"},
      {"cert-err33-c", "CheckedFunctions", "^::aligned_alloc$;^::asctime_s$;^::at_quick_exit$;^::atexit$;^::bsearch$;^::bsearch_s$;^::btowc$;^::c16rtomb$;^::c32rtomb$;^::calloc$;^::clock$;^::cnd_broadcast$;^::cnd_init$;^::cnd_signal$;^::cnd_timedwait$;^::cnd_wait$;^::ctime_s$;^::fclose$;^::fflush$;^::fgetc$;^::fgetpos$;^::fgets$;^::fgetwc$;^::fopen$;^::fopen_s$;^::fprintf$;^::fprintf_s$;^::fputc$;^::fputs$;^::fputwc$;^::fputws$;^::fread$;^::freopen$;^::freopen_s$;^::fscanf$;^::fscanf_s$;^::fseek$;^::fsetpos$;^::ftell$;^::fwprintf$;^::fwprintf_s$;^::fwrite$;^::fwscanf$;^::fwscanf_s$;^::getc$;^::getchar$;^::getenv$;^::getenv_s$;^::gets_s$;^::getwc$;^::getwchar$;^::gmtime$;^::gmtime_s$;^::localtime$;^::localtime_s$;^::malloc$;^::mbrtoc16$;^::mbrtoc32$;^::mbsrtowcs$;^::mbsrtowcs_s$;^::mbstowcs$;^::mbstowcs_s$;^::memchr$;^::mktime$;^::mtx_init$;^::mtx_lock$;^::mtx_timedlock$;^::mtx_trylock$;^::mtx_unlock$;^::printf_s$;^::putc$;^::putwc$;^::raise$;^::realloc$;^::remove$;^::rename$;^::scanf$;^::scanf_s$;^::setlocale$;^::setvbuf$;^::signal$;^::snprintf$;^::snprintf_s$;^::sprintf$;^::sprintf_s$;^::sscanf$;^::sscanf_s$;^::strchr$;^::strerror_s$;^::strftime$;^::strpbrk$;^::strrchr$;^::strstr$;^::strtod$;^::strtof$;^::strtoimax$;^::strtok$;^::strtok_s$;^::strtol$;^::strtold$;^::strtoll$;^::strtoul$;^::strtoull$;^::strtoumax$;^::strxfrm$;^::swprintf$;^::swprintf_s$;^::swscanf$;^::swscanf_s$;^::thrd_create$;^::thrd_detach$;^::thrd_join$;^::thrd_sleep$;^::time$;^::timespec_get$;^::tmpfile$;^::tmpfile_s$;^::tmpnam$;^::tmpnam_s$;^::tss_create$;^::tss_get$;^::tss_set$;^::ungetc$;^::ungetwc$;^::vfprintf$;^::vfprintf_s$;^::vfscanf$;^::vfscanf_s$;^::vfwprintf$;^::vfwprintf_s$;^::vfwscanf$;^::vfwscanf_s$;^::vprintf_s$;^::vscanf$;^::vscanf_s$;^::vsnprintf$;^::vsnprintf_s$;^::vsprintf$;^::vsprintf_s$;^::vsscanf$;^::vsscanf_s$;^::vswprintf$;^::vswprintf_s$;^::vswscanf$;^::vswscanf_s$;^::vwprintf_s$;^::vwscanf$;^::vwscanf_s$;^::wcrtomb$;^::wcschr$;^::wcsftime$;^::wcspbrk$;^::wcsrchr$;^::wcsrtombs$;^::wcsrtombs_s$;^::wcsstr$;^::wcstod$;^::wcstof$;^::wcstoimax$;^::wcstok$;^::wcstok_s$;^::wcstol$;^::wcstold$;^::wcstoll$;^::wcstombs$;^::wcstombs_s$;^::wcstoul$;^::wcstoull$;^::wcstoumax$;^::wcsxfrm$;^::wctob$;^::wctrans$;^::wctype$;^::wmemchr$;^::wprintf_s$;^::wscanf$;^::wscanf_s$"},
      {"cert-err61-cpp", "CheckThrowTemporaries", "true"},
      {"cert-err61-cpp", "MaxSize", "18446744073709551615"},
      {"cert-err61-cpp", "WarnOnLargeObject", "false"},
      {"cert-int09-c", "AllowExplicitSequentialInitialValues", "true"},
      {"cert-int09-c", "AllowExplicitZeroFirstInitialValue", "true"},
      {"cert-oop54-cpp", "WarnOnlyIfThisHasSuspiciousField", "false"},
      {"cert-str34-c", "CharTypedefsToIgnore", ""},
      {"cert-str34-c", "DiagnoseSignedUnsignedCharComparisons", "false"},
      {"cppcoreguidelines-avoid-c-arrays", "AllowStringArrays", "false"},
      {"cppcoreguidelines-avoid-do-while", "IgnoreMacros", "false"},
      {"cppcoreguidelines-avoid-goto", "IgnoreMacros", "false"},
      {"cppcoreguidelines-avoid-magic-numbers", "IgnoreAllFloatingPointValues", "false"},
      {"cppcoreguidelines-avoid-magic-numbers", "IgnoreBitFieldsWidths", "true"},
      {"cppcoreguidelines-avoid-magic-numbers", "IgnorePowersOf2IntegerValues", "false"},
      {"cppcoreguidelines-avoid-magic-numbers", "IgnoreTypeAliases", "false"},
      {"cppcoreguidelines-avoid-magic-numbers", "IgnoreUserDefinedLiterals", "false"},
      {"cppcoreguidelines-avoid-magic-numbers", "IgnoredFloatingPointValues", "1.0;100.0;"},
      {"cppcoreguidelines-avoid-magic-numbers", "IgnoredIntegerValues", "1;2;3;4;"},
      {"cppcoreguidelines-explicit-virtual-functions", "FinalSpelling", "final"},
      {"cppcoreguidelines-explicit-virtual-functions", "IgnoreDestructors", "false"},
      {"cppcoreguidelines-explicit-virtual-functions", "OverrideSpelling", "override"},
      {"cppcoreguidelines-macro-usage", "AllowedRegexp", "^DEBUG_*"},
      {"cppcoreguidelines-macro-usage", "CheckCapsOnly", "false"},
      {"cppcoreguidelines-narrowing-conversions", "IgnoreConversionFromTypes", ""},
      {"cppcoreguidelines-narrowing-conversions", "WarnOnEquivalentBitWidth", "true"},
      {"cppcoreguidelines-narrowing-conversions", "WarnOnFloatingPointNarrowingConversion", "true"},
      {"cppcoreguidelines-narrowing-conversions", "WarnOnIntegerNarrowingConversion", "true"},
      {"cppcoreguidelines-narrowing-conversions", "WarnOnIntegerToFloatingPointNarrowingConversion", "true"},
      {"cppcoreguidelines-non-private-member-variables-in-classes", "IgnoreClassesWithAllMemberVariablesBeingPublic", "true"},
      {"cppcoreguidelines-non-private-member-variables-in-classes", "IgnorePublicMemberVariables", "false"},
      {"cppcoreguidelines-pro-type-member-init", "IgnoreArrays", "false"},
      {"cppcoreguidelines-pro-type-member-init", "UseAssignment", "false"},
      {"cppcoreguidelines-special-member-functions", "IgnoreMacros", "true"},
      {"google-readability-braces-around-statements", "ShortStatementLines", "1"},
      {"google-readability-function-size", "BranchThreshold", "none"},
      {"google-readability-function-size", "LineThreshold", "none"},
      {"google-readability-function-size", "NestingThreshold", "none"},
      {"google-readability-function-size", "ParameterThreshold", "none"},
      {"google-readability-function-size", "StatementThreshold", "800"},
      {"google-readability-function-size", "VariableThreshold", "none"},
      {"google-runtime-int", "SignedTypePrefix", "int"},
      {"google-runtime-int", "TypeSuffix", ""},
      {"google-runtime-int", "UnsignedTypePrefix", "uint"},
      {"llvm-else-after-return", "WarnOnConditionVariables", "false"},
      {"llvm-else-after-return", "WarnOnUnfixable", "false"},
      {"llvm-namespace-comment", "ShortNamespaceLines", "1"},
      {"llvm-namespace-comment", "SpacesBeforeComments", "1"},
      {"misc-const-correctness", "AnalyzeAutoVariables", "true"},
      {"misc-const-correctness", "AnalyzeParameters", "true"},
      {"misc-const-correctness", "AnalyzePointers", "true"},
      {"misc-const-correctness", "AnalyzeReferences", "true"},
      {"misc-const-correctness", "AnalyzeValues", "true"},
      {"misc-const-correctness", "WarnPointersAsPointers", "true"},
      {"misc-const-correctness", "WarnPointersAsValues", "false"},
      {"misc-header-include-cycle", "IgnoredFilesList", ""},
      {"misc-include-cleaner", "IgnoreHeaders", ""},
      {"misc-include-cleaner", "MissingIncludes", "true"},
      {"misc-include-cleaner", "UnusedIncludes", "true"},
      {"misc-non-private-member-variables-in-classes", "IgnoreClassesWithAllMemberVariablesBeingPublic", "false"},
      {"misc-non-private-member-variables-in-classes", "IgnorePublicMemberVariables", "false"},
      {"misc-throw-by-value-catch-by-reference", "CheckThrowTemporaries", "true"},
      {"misc-throw-by-value-catch-by-reference", "MaxSize", "18446744073709551615"},
      {"misc-throw-by-value-catch-by-reference", "WarnOnLargeObject", "false"},
      {"misc-unused-parameters", "IgnoreMacroParameters", "false"},
      {"misc-unused-parameters", "IgnoreVirtual", "false"},
      {"misc-unused-parameters", "StrictMode", "false"},
      {"modernize-avoid-c-arrays", "AllowStringArrays", "false"},
      {"modernize-use-auto", "MinTypeNameLength", "5"},
      {"modernize-use-override", "FinalSpelling", "final"},
      {"modernize-use-override", "IgnoreDestructors", "false"},
      {"modernize-use-override", "OverrideSpelling", "override"},
      {"modernize-use-std-numbers", "DiffThreshold", "0.001"},
      {"modernize-use-using", "IgnoreExternC", "true"},
      {"performance-enum-size", "EnumIgnoreList", ""},
      {"performance-move-const-arg", "CheckMoveToConstRef", "true"},
      {"performance-move-const-arg", "CheckTriviallyCopyableMove", "true"},
      {"readability-else-after-return", "WarnOnConditionVariables", "true"},
      {"readability-else-after-return", "WarnOnUnfixable", "true"},
      {"readability-enum-initial-value", "AllowExplicitSequentialInitialValues", "true"},
      {"readability-enum-initial-value", "AllowExplicitZeroFirstInitialValue", "true"},
      {"readability-function-cognitive-complexity", "IgnoreMacros", "false"},
      {"readability-function-size", "BranchThreshold", "none"},
      {"readability-function-size", "NestingThreshold", "none"},
      {"readability-function-size", "VariableThreshold", "none"},
      {"readability-implicit-bool-conversion", "AllowIntegerConditions", "false"},
      {"readability-implicit-bool-conversion", "AllowPointerConditions", "false"},
      {"readability-inconsistent-declaration-parameter-name", "Strict", "false"},
      {"readability-magic-numbers", "IgnoreAllFloatingPointValues", "false"},
      {"readability-magic-numbers", "IgnoreBitFieldsWidths", "true"},
      {"readability-magic-numbers", "IgnoreTypeAliases", "false"},
      {"readability-magic-numbers", "IgnoreUserDefinedLiterals", "false"},
      {"readability-operators-representation", "BinaryOperators", ""},
      {"readability-operators-representation", "OverloadedOperators", ""},
      {"readability-simplify-boolean-expr", "SimplifyDeMorgan", "true"},
      {"llvm-qualified-auto", "AllowedTypes", ""},
      {"performance-for-range-copy", "AllowedTypes", ""},
      {"performance-for-range-copy", "WarnOnAllAutoCopies", "false"},
      {"performance-unnecessary-copy-initialization", "AllowedTypes", ""},
      {"performance-unnecessary-value-param", "AllowedTypes", ""},
      {"readability-qualified-auto", "AllowedTypes", ""},
  });
  return kOptions;
}

/* ========================================================================= */
/* Minimal JSON parser for compile_commands.json                             */
/* ========================================================================= */

namespace {

struct JsonParser {
  const std::string &s;
  size_t pos = 0;

  void skip_ws() {
    while (pos < s.size() &&
           (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n')) {
      ++pos;
    }
  }

  bool consume(char c) {
    skip_ws();
    if (pos < s.size() && s[pos] == c) {
      ++pos;
      return true;
    }
    return false;
  }

  bool parse_string(std::string &out) {
    skip_ws();
    if (pos >= s.size() || s[pos] != '"') return false;
    ++pos;
    out.clear();
    while (pos < s.size() && s[pos] != '"') {
      if (s[pos] == '\\' && pos + 1 < s.size()) {
        ++pos;
        char e = s[pos++];
        switch (e) {
          case '"': out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/': out.push_back('/'); break;
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          default: out.push_back(e); break;
        }
      } else {
        out.push_back(s[pos++]);
      }
    }
    if (pos < s.size() && s[pos] == '"') {
      ++pos;
      return true;
    }
    return false;
  }

  bool skip_value() {
    skip_ws();
    if (pos >= s.size()) return false;
    char c = s[pos];
    if (c == '"') {
      std::string dummy;
      return parse_string(dummy);
    }
    if (c == '{') {
      ++pos;
      if (consume('}')) return true;
      for (;;) {
        std::string k;
        if (!parse_string(k)) return false;
        if (!consume(':')) return false;
        if (!skip_value()) return false;
        if (consume('}')) return true;
        if (!consume(',')) return false;
      }
    }
    if (c == '[') {
      ++pos;
      if (consume(']')) return true;
      for (;;) {
        if (!skip_value()) return false;
        if (consume(']')) return true;
        if (!consume(',')) return false;
      }
    }
    while (pos < s.size() && s[pos] != ',' && s[pos] != '}' && s[pos] != ']' &&
           s[pos] != ' ' && s[pos] != '\t' && s[pos] != '\r' && s[pos] != '\n') {
      ++pos;
    }
    return true;
  }
};

std::vector<std::string> split_shell_command(const std::string &cmd) {
  std::vector<std::string> out;
  std::string cur;
  bool in_s = false, in_d = false, has_tok = false;
  for (size_t i = 0; i < cmd.size(); ++i) {
    char c = cmd[i];
    if (in_s) {
      if (c == '\'') in_s = false;
      else cur.push_back(c);
    } else if (in_d) {
      if (c == '"') in_d = false;
      else if (c == '\\' && i + 1 < cmd.size()) cur.push_back(cmd[++i]);
      else cur.push_back(c);
    } else {
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        if (has_tok) {
          out.push_back(cur);
          cur.clear();
          has_tok = false;
        }
      } else if (c == '\'') {
        in_s = true;
        has_tok = true;
      } else if (c == '"') {
        in_d = true;
        has_tok = true;
      } else if (c == '\\' && i + 1 < cmd.size()) {
        cur.push_back(cmd[++i]);
        has_tok = true;
      } else {
        cur.push_back(c);
        has_tok = true;
      }
    }
  }
  if (has_tok) out.push_back(cur);
  return out;
}

std::string resolve_path(const std::string &dir, const std::string &p) {
  if (p.empty() || p[0] == '/' || dir.empty()) return p;
  if (dir.back() == '/') return dir + p;
  return dir + "/" + p;
}

}  // namespace

std::vector<std::string> extract_compiler_flags(const std::vector<std::string> &raw_args,
                                                const std::string &dir) {
  std::vector<std::string> out;
  for (size_t i = 0; i < raw_args.size(); ++i) {
    const std::string &a = raw_args[i];
    if (a == "-I" && i + 1 < raw_args.size()) {
      out.push_back("-I");
      out.push_back(resolve_path(dir, raw_args[++i]));
    } else if (a.rfind("-I", 0) == 0 && a.size() > 2) {
      out.push_back("-I" + resolve_path(dir, a.substr(2)));
    } else if ((a == "-isystem" || a == "-iquote") && i + 1 < raw_args.size()) {
      out.push_back("--sys_include=" + resolve_path(dir, raw_args[++i]));
    } else if (a.rfind("-isystem", 0) == 0 && a.size() > 8) {
      out.push_back("--sys_include=" + resolve_path(dir, a.substr(8)));
    } else if ((a == "-D" || a == "-U") && i + 1 < raw_args.size()) {
      out.push_back(a);
      out.push_back(raw_args[++i]);
    } else if ((a.rfind("-D", 0) == 0 || a.rfind("-U", 0) == 0) && a.size() > 2) {
      out.push_back(a);
    } else if (a.rfind("-std=", 0) == 0) {
      out.push_back(a);
    } else if (a == "-include" && i + 1 < raw_args.size()) {
      out.push_back("--preinclude");
      out.push_back(resolve_path(dir, raw_args[++i]));
    } else if (a == "-x" && i + 1 < raw_args.size()) {
      out.push_back(a);
      out.push_back(raw_args[++i]);
    } else if (a == "-fopenmp" || a.rfind("-fopenmp=", 0) == 0) {
      out.push_back("-fopenmp"); /* tier2_checks.cc: openmp-exception-escape */
    }
  }
  return out;
}

bool CompileDatabase::load_from_path(const std::string &build_path) {
  entries_.clear();
  std::string json_path = build_path;
  if (dir_exists(build_path)) {
    json_path = build_path + "/compile_commands.json";
  }
  std::ifstream in(json_path, std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  std::string content = ss.str();

  JsonParser jp{content, 0};
  if (!jp.consume('[')) return false;
  if (jp.consume(']')) return true;

  for (;;) {
    if (!jp.consume('{')) break;
    Entry e;
    std::string command_str;
    if (!jp.consume('}')) {
      for (;;) {
        std::string key;
        if (!jp.parse_string(key)) return !entries_.empty();
        if (!jp.consume(':')) return !entries_.empty();
        if (key == "directory") {
          jp.parse_string(e.directory);
        } else if (key == "file") {
          jp.parse_string(e.file);
        } else if (key == "command") {
          jp.parse_string(command_str);
        } else if (key == "arguments") {
          if (jp.consume('[')) {
            if (!jp.consume(']')) {
              for (;;) {
                std::string arg;
                if (!jp.parse_string(arg)) break;
                e.raw_args.push_back(std::move(arg));
                if (jp.consume(']')) break;
                if (!jp.consume(',')) break;
              }
            }
          }
        } else {
          jp.skip_value();
        }
        if (jp.consume('}')) break;
        if (!jp.consume(',')) break;
      }
    }
    if (e.raw_args.empty() && !command_str.empty()) {
      e.raw_args = split_shell_command(command_str);
    }
    std::string full = resolve_path(e.directory, e.file);
    e.canonical_file = canonical_path(full);
    entries_.push_back(std::move(e));
    if (jp.consume(']')) break;
    if (!jp.consume(',')) break;
  }
  return !entries_.empty();
}

CompileCommand CompileDatabase::lookup(const std::string &file_path) const {
  CompileCommand res;
  if (entries_.empty()) return res;
  std::string canon = canonical_path(file_path);
  for (const auto &e : entries_) {
    if (e.canonical_file == canon || e.file == file_path) {
      res.directory = e.directory;
      res.file = e.file;
      res.args = extract_compiler_flags(e.raw_args, e.directory);
      res.raw = e.raw_args;
      res.found = true;
      return res;
    }
  }
  /* Fallback: match by basename if unique */
  auto base_of = [](const std::string &p) {
    size_t pos = p.find_last_of('/');
    return pos == std::string::npos ? p : p.substr(pos + 1);
  };
  std::string target_base = base_of(canon);
  for (const auto &e : entries_) {
    if (base_of(e.canonical_file) == target_base) {
      res.directory = e.directory;
      res.file = e.file;
      res.args = extract_compiler_flags(e.raw_args, e.directory);
      res.raw = e.raw_args;
      res.found = true;
      return res;
    }
  }
  return res;
}

}  // namespace edgtidy

extern "C" int edg_tidy_option_exact(const char *name, const char *option, int def) {
  return edgtidy::option_exact(name, option, def != 0);
}

extern "C" const char *edg_tidy_option(const char *check, const char *name) {
  const std::string *v = edgtidy::find_option(check, name);
  return v ? v->c_str() : nullptr;
}

extern "C" long long edg_tidy_option_int(const char *check, const char *name, long long def) {
  return edgtidy::option_int(check, name, def);
}

extern "C" int edg_tidy_option_bool(const char *check, const char *name, int def) {
  return edgtidy::option_bool(check, name, def != 0);
}

extern "C" int edg_tidy_regex_found(const char *pattern, const char *text) {
  try {
    return std::regex_search(text, std::regex(pattern));
  } catch (const std::regex_error &) {
    return 0;
  }
}
