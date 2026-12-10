/* Prism's parser for an mrbbc program (prism_native.c): PrismNative.prism_serialize_parse and prism_serialize_lex. */
#ifndef MRBC_RB_PRISM_NATIVE_H
#define MRBC_RB_PRISM_NATIVE_H

/* Defines module PrismNative and its two methods, and installs the runtime's native hook that runs them. Call it inside
 * mrbbc_run, before the program's top level (mrb_irep_0). */
void prism_native_install(void);

#endif
