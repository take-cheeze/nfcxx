/* bugprone: see ext.h. */
#include "ext.h"

namespace edgtidy {
namespace {

const RegisterExtension reg({
    {
     {"bugprone-multiple-new-in-one-expression", 2, false, nullptr},
     {"bugprone-unhandled-exception-at-new", 2, false, nullptr},
     {"bugprone-too-small-loop-variable", 2, false, nullptr},
     {"bugprone-swapped-arguments", 2, false, nullptr},
     {"bugprone-misplaced-widening-cast", 2, false, nullptr},
     {"bugprone-suspicious-enum-usage", 2, false, nullptr},
     {"bugprone-multi-level-implicit-pointer-conversion", 2, false, nullptr},
     {"bugprone-fold-init-type", 2, false, nullptr},
     {"bugprone-stringview-nullptr", 2, false, nullptr},
     {"bugprone-suspicious-stringview-data-usage", 2, false, nullptr},
     {"bugprone-optional-value-conversion", 2, false, nullptr},
     {"bugprone-unintended-char-ostream-output", 2, false, nullptr},
     {"bugprone-nondeterministic-pointer-iteration-order", 2, false, nullptr},
     {"bugprone-pointer-arithmetic-on-polymorphic-object", 2, false, nullptr},
     {"bugprone-bitwise-pointer-cast", 2, false, nullptr},
     {"bugprone-compare-pointer-to-member-virtual-function", 2, false, nullptr},
     {"bugprone-missing-end-comparison", 2, false, nullptr},
     {"bugprone-unhandled-code-paths", 2, false, nullptr},
     {"bugprone-exception-escape", 2, false, nullptr},
     {"bugprone-unsafe-to-allow-exceptions", 2, false, nullptr},
     {"cert-ctr56-cpp", 2, false, "bugprone-pointer-arithmetic-on-polymorphic-object"},
    },
    {},
    {},
});

}  // namespace
}  // namespace edgtidy
