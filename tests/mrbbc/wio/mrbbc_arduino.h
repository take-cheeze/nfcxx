/* The Arduino API for a Ruby program lowered by tools/mrbbc for the Wio Terminal (mrbbc_arduino.c; docs/notes/mrbbc-pathb.md,
 * "An Arduino sketch for the Wio"). C99, and extern "C" under C++, so a sketch includes it. */
#ifndef MRBBC_ARDUINO_H
#define MRBBC_ARDUINO_H
#include "mrbrt.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Defines the binding: the functions pinMode, digitalWrite, digitalRead, analogRead, analogWrite, delay, millis and micros
 * as private methods of Object (a call without a receiver, as in a C sketch) and as module functions of the module Arduino
 * (Arduino.digitalWrite(...)), and the constants HIGH, LOW, INPUT, OUTPUT, INPUT_PULLUP and LED_BUILTIN at the top level
 * and in Arduino. Call it in the entry that mrbbc_run or mrbbc_run_status runs, before the program's mrb_irep_0: it
 * allocates objects, so the collector must be on. A second call does nothing. It installs the runtime's native method hook
 * (mrbbc_set_native_hook), so it does not combine with another native gem's hook. The program must be lowered with
 * --native-method=NAME for each of the eight names (tests/mrbbc/wio/build.sh --arduino passes them). */
void mrbbc_arduino_init(void);

#ifdef __cplusplus
}
#endif
#endif
