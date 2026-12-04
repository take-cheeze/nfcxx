/* mruby/error.h over the mrbbc runtime: the exception classes by name (raised through mrbbc_raise) */
#ifndef NFCX_MRUBY_COMPAT_ERROR_H
#define NFCX_MRUBY_COMPAT_ERROR_H
#include "../mruby.h"
#ifdef __cplusplus
#define E_RUNTIME_ERROR nfcx_class_named("RuntimeError", 1)
#define E_ARGUMENT_ERROR nfcx_class_named("ArgumentError", 1)
#define E_TYPE_ERROR nfcx_class_named("TypeError", 1)
#define E_NAME_ERROR nfcx_class_named("NameError", 1)
#define E_RANGE_ERROR nfcx_class_named("RangeError", 1)
#define E_INDEX_ERROR nfcx_class_named("IndexError", 1)
#define E_NOMETHOD_ERROR nfcx_class_named("NoMethodError", 1)
#else
#define E_NAME_ERROR mrb_class_get(mrb, "NameError")
#define E_RANGE_ERROR mrb_class_get(mrb, "RangeError")
#define E_INDEX_ERROR mrb_class_get(mrb, "IndexError")
#define E_NOMETHOD_ERROR mrb_class_get(mrb, "NoMethodError")
#endif
#endif
