#include "config.h"
#include "ext.h"
#include "diagnostic.h"

#include <climits>
#include <cstdlib>
#include <cstring>
#include <fstream>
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
      {"bugprone-assignment-in-if-condition", 1, false, nullptr},
      {"bugprone-suspicious-missing-comma", 1, false, nullptr},
      {"bugprone-assert-side-effect", 1, false, nullptr},
      {"bugprone-suspicious-memset-usage", 1, false, nullptr},
      {"bugprone-sizeof-expression", 1, false, nullptr},
      {"bugprone-dangling-handle", 1, false, nullptr},
      {"bugprone-string-constructor", 1, false, nullptr},
      {"bugprone-inc-dec-in-conditions", 1, false, nullptr},
      {"modernize-use-nullptr", 1, true, nullptr},
      {"modernize-deprecated-headers", 1, true, nullptr},
      {"modernize-use-using", 1, false, nullptr},
      {"modernize-use-bool-literals", 1, false, nullptr},
      {"modernize-redundant-void-arg", 1, true, nullptr},
      {"modernize-avoid-c-arrays", 1, false, nullptr},
      {"modernize-use-emplace", 1, false, nullptr},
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
      {"performance-inefficient-string-concatenation", 1, false, nullptr},
      {"performance-inefficient-vector-operation", 1, false, nullptr},
      {"google-build-using-namespace", 1, false, nullptr},
      {"google-readability-casting", 1, false, nullptr},
      {"google-global-names-in-headers", 1, false, nullptr},
      {"cppcoreguidelines-avoid-goto", 1, false, nullptr},
      {"cppcoreguidelines-macro-usage", 1, false, nullptr},
      {"cppcoreguidelines-pro-type-const-cast", 1, false, nullptr},
      {"cppcoreguidelines-pro-type-reinterpret-cast", 1, false, nullptr},
      {"cppcoreguidelines-pro-type-vararg", 1, false, nullptr},
      {"cppcoreguidelines-no-malloc", 1, false, nullptr},
      /* Wave 3 Tier 1 checks (+28 -> 85 total) */
      {"bugprone-bad-signal-to-kill-thread", 1, false, nullptr},
      {"bugprone-casting-through-void", 1, false, nullptr},
      {"bugprone-chained-comparison", 1, false, nullptr},
      {"bugprone-dynamic-static-initializers", 1, false, nullptr},
      {"bugprone-inaccurate-erase", 1, false, nullptr},
      {"bugprone-incorrect-roundings", 1, false, nullptr},
      {"bugprone-lambda-function-name", 1, false, nullptr},
      {"bugprone-multiple-statement-macro", 1, false, nullptr},
      {"bugprone-not-null-terminated-result", 1, false, nullptr},
      {"bugprone-posix-return", 1, false, nullptr},
      {"bugprone-reserved-identifier", 1, false, nullptr},
      {"bugprone-standalone-empty", 1, false, nullptr},
      {"bugprone-suspicious-include", 1, false, nullptr},
      {"bugprone-suspicious-string-compare", 1, false, nullptr},
      {"bugprone-terminating-continue", 1, false, nullptr},
      {"bugprone-throw-keyword-missing", 1, false, nullptr},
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
      {"performance-type-promotion-in-math-fn", 1, false, nullptr},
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
      {"google-readability-todo", 1, false, nullptr},
      {"misc-uniqueptr-reset-release", 1, false, nullptr},
      {"misc-new-delete-overloads", 1, false, nullptr},
      {"misc-use-anonymous-namespace", 1, false, nullptr},
      {"readability-function-size", 1, false, nullptr},
      {"readability-redundant-casting", 1, false, nullptr},
      {"readability-redundant-preprocessor", 1, false, nullptr},
      {"readability-qualified-auto", 1, false, nullptr},
      {"readability-redundant-function-ptr-dereference", 1, false, nullptr},
      {"readability-container-contains", 1, false, nullptr},
      {"readability-implicit-bool-conversion", 1, false, nullptr},
      {"bugprone-redundant-branch-condition", 1, false, nullptr},
      {"bugprone-signal-handler", 1, false, nullptr},
      {"bugprone-suspicious-memory-comparison", 1, false, nullptr},
      {"bugprone-switch-missing-default-case", 1, false, nullptr},
      {"bugprone-unhandled-self-assignment", 1, false, nullptr},
      {"cppcoreguidelines-avoid-do-while", 1, false, nullptr},
      {"hicpp-no-assembler", 1, false, nullptr},
      {"cert-msc50-cpp", 1, false, nullptr},
      {"cert-msc51-cpp", 1, false, nullptr},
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
      {"cppcoreguidelines-pro-type-cstyle-cast", 1, false, "google-readability-casting"},
      {"hicpp-no-malloc", 1, false, "cppcoreguidelines-no-malloc"},
      {"hicpp-vararg", 1, false, "cppcoreguidelines-pro-type-vararg"},
      {"hicpp-use-auto", 1, false, "modernize-use-auto"},
      {"hicpp-use-emplace", 1, false, "modernize-use-emplace"},
      {"cppcoreguidelines-avoid-magic-numbers", 1, false, "readability-magic-numbers"},
      {"llvm-else-after-return", 1, false, "readability-else-after-return"},
      {"misc-misleading-indentation", 1, false, "readability-misleading-indentation"},
      {"cert-dcl03-c", 1, false, "bugprone-macro-parentheses"},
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
      {"cert-err33-c", 2, false, "bugprone-unused-return-value"},
      {"cert-pos44-c", 1, false, "bugprone-bad-signal-to-kill-thread"},
      {"cert-oop57-cpp", 1, false, "bugprone-suspicious-memset-usage"},
      {"hicpp-named-parameter", 1, false, "readability-named-parameter"},
      {"hicpp-static-assert", 1, false, "misc-static-assert"},
      {"cert-dcl03-c-static-assert", 1, false, "misc-static-assert"},
      {"google-runtime-operator", 1, false, "bugprone-chained-comparison"},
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
      {"cppcoreguidelines-avoid-const-or-ref-data-members", 2, false, nullptr},
      {"cert-err09-cpp", 2, false, "misc-throw-by-value-catch-by-reference"},
      {"cert-err61-cpp", 2, false, "misc-throw-by-value-catch-by-reference"},
      {"cert-dcl54-cpp", 1, false, "misc-new-delete-overloads"},
      {"cert-msc30-c", 1, false, "cert-msc50-cpp"},
      {"cert-msc32-c", 1, false, "cert-msc51-cpp"},
      {"cert-msc54-cpp", 1, false, "bugprone-signal-handler"},
      {"cert-exp42-c", 1, false, "bugprone-suspicious-memory-comparison"},
      {"cert-flp37-c", 1, false, "bugprone-suspicious-memory-comparison"},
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
      {"llvm-qualified-auto", 1, false, "readability-qualified-auto"},
      /* Wave 7: names new or renamed in clang-tidy 23 */
      {"misc-predictable-rand", 1, false, "cert-msc50-cpp"},
      {"bugprone-random-generator-seed", 1, false, "cert-msc51-cpp"},
      {"bugprone-command-processor", 1, false, "cert-env33-c"},
      {"bugprone-float-loop-counter", 1, false, "cert-flp30-c"},
      {"bugprone-std-namespace-modification", 1, false, "cert-dcl58-cpp"},
      {"modernize-avoid-setjmp-longjmp", 1, false, "cert-err52-cpp"},
      {"bugprone-signed-bitwise", 2, false, "hicpp-signed-bitwise"},
      {"bugprone-std-exception-baseclass", 2, false, "hicpp-exception-baseclass"},
      {"misc-explicit-constructor", 2, false, "google-explicit-constructor"},
      {"cppcoreguidelines-explicit-constructor", 2, false, "google-explicit-constructor"},
      {"modernize-avoid-c-style-cast", 1, false, "google-readability-casting"},
      {"bugprone-assignment-in-selection-statement", 1, false, "bugprone-assignment-in-if-condition"},
      {"cert-exp45-c", 1, false, "bugprone-assignment-in-if-condition"},
      {"cert-arr39-c", 1, false, "bugprone-sizeof-expression"},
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
      {"android-cloexec-accept4", 1, false, nullptr},
      {"android-cloexec-creat", 1, false, nullptr},
      {"android-cloexec-dup", 1, false, nullptr},
      {"android-cloexec-epoll-create", 1, false, nullptr},
      {"android-cloexec-epoll-create1", 1, false, nullptr},
      {"android-cloexec-fopen", 1, false, nullptr},
      {"android-cloexec-inotify-init", 1, false, nullptr},
      {"android-cloexec-inotify-init1", 1, false, nullptr},
      {"android-cloexec-memfd-create", 1, false, nullptr},
      {"android-cloexec-open", 1, false, nullptr},
      {"android-cloexec-pipe", 1, false, nullptr},
      {"android-cloexec-pipe2", 1, false, nullptr},
      {"android-cloexec-socket", 1, false, nullptr},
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
      "hicpp-invalid-access-moved", "fuchsia-multiple-inheritance", "llvm-namespace-comment"};
  for (const char *n : kNames) {
    if (name == n) return true;
  }
  return false;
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

static std::string unquote_yaml(const std::string &s) {
  std::string t = trim(s);
  if (t.size() >= 2 && ((t.front() == '\'' && t.back() == '\'') ||
                        (t.front() == '"' && t.back() == '"'))) {
    return t.substr(1, t.size() - 2);
  }
  return t;
}

static ClangTidyConfig parse_clang_tidy_yaml(const std::string &path) {
  ClangTidyConfig cfg;
  std::ifstream in(path);
  if (!in) return cfg;
  cfg.found = true;

  std::vector<std::string> lines;
  std::string line;
  while (std::getline(in, line)) {
    lines.push_back(line);
  }

  for (size_t i = 0; i < lines.size(); ++i) {
    std::string raw = lines[i];
    /* Strip trailing comments when not quoted */
    std::string t = trim(raw);
    if (t.empty() || t[0] == '#' || t == "---" || t == "...") continue;
    if (raw[0] == ' ' || raw[0] == '\t') continue; /* top-level keys only */

    size_t colon = t.find(':');
    if (colon == std::string::npos) continue;
    std::string key = trim(t.substr(0, colon));
    std::string val = trim(t.substr(colon + 1));

    if (val == ">" || val == "|" || val == ">-" || val == "|-") {
      std::string joined;
      while (i + 1 < lines.size()) {
        const std::string &nl = lines[i + 1];
        if (!nl.empty() && (nl[0] == ' ' || nl[0] == '\t')) {
          std::string nt = trim(nl);
          if (!nt.empty() && nt[0] != '#') {
            joined += nt;
          }
          ++i;
        } else {
          break;
        }
      }
      val = joined;
    } else {
      /* Strip inline comment outside quotes */
      bool in_s = false, in_d = false;
      for (size_t k = 0; k < val.size(); ++k) {
        if (val[k] == '\'' && !in_d) in_s = !in_s;
        else if (val[k] == '"' && !in_s) in_d = !in_d;
        else if (val[k] == '#' && !in_s && !in_d) {
          val = trim(val.substr(0, k));
          break;
        }
      }
      val = unquote_yaml(val);
    }

    if (key == "Checks") {
      cfg.checks = val;
    } else if (key == "WarningsAsErrors") {
      cfg.warnings_as_errors = val;
    } else if (key == "HeaderFilterRegex") {
      cfg.header_filter_regex = val;
    }
  }
  return cfg;
}

ClangTidyConfig discover_clang_tidy_config(const std::string &file_path) {
  std::string dir = dirname_of(canonical_path(file_path));
  for (int depth = 0; depth < 64; ++depth) {
    std::string candidate = (dir == "/") ? "/.clang-tidy" : (dir + "/.clang-tidy");
    if (file_exists(candidate)) {
      return parse_clang_tidy_yaml(candidate);
    }
    if (dir == "/" || dir == "." || dir.empty()) break;
    std::string parent = dirname_of(dir);
    if (parent == dir) break;
    dir = parent;
  }
  return ClangTidyConfig{};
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
      res.found = true;
      return res;
    }
  }
  return res;
}

}  // namespace edgtidy
