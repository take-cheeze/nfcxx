/* The Arduino API for a Ruby program lowered by tools/mrbbc for the Wio Terminal (mrbbc_arduino.c; docs/notes/mrbbc-pathb.md,
 * "An Arduino sketch for the Wio"). C99, and extern "C" under C++, so a sketch includes it. */
#ifndef MRBBC_ARDUINO_H
#define MRBBC_ARDUINO_H
#include <stddef.h>

#include "mrbrt.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Defines the binding: the functions pinMode, digitalWrite, digitalRead, analogRead, analogWrite, delay, millis and micros
 * as private methods of Object (a call without a receiver, as in a C sketch) and as module functions of the module Arduino
 * (Arduino.digitalWrite(...)), the constants HIGH, LOW, INPUT, OUTPUT, INPUT_PULLUP and LED_BUILTIN at the top level and in
 * Arduino, and the module Serial (also Arduino::Serial) with begin, print, println, write, available, read and flush, which
 * call the serial shims below. Call it in the entry that mrbbc_run or mrbbc_run_status runs, before the program's
 * mrb_irep_0: it allocates objects, so the collector must be on. A second call does nothing. It installs the runtime's
 * native method hook (mrbbc_set_native_hook), so it does not combine with another native gem's hook. The program must be
 * lowered with --native-method=NAME for each of the fifteen names (tests/mrbbc/wio/build.sh --arduino passes them). */
void mrbbc_arduino_init(void);

/* The serial shims: Ruby's Serial calls these, and the sketch (C++) defines them with the core's Serial object, e.g.
 *   void mrbbc_arduino_serial_begin(long baud) { Serial.begin(baud); }
 *   size_t mrbbc_arduino_serial_write(const char *p, size_t n) { return Serial.write((const uint8_t *)p, n); }
 *   int mrbbc_arduino_serial_available(void) { return Serial.available(); }
 *   int mrbbc_arduino_serial_read(void) { return Serial.read(); }
 *   void mrbbc_arduino_serial_flush(void) { Serial.flush(); }
 * (this header declares them extern "C", so a definition after the #include has C linkage). mrbbc_arduino.c has weak
 * definitions that do nothing (write takes no byte and returns 0, available is 0, read is -1), so a sketch that does not
 * use Serial links without them. write returns the number of bytes taken, read a byte (0-255) or -1 when none is there. */
void mrbbc_arduino_serial_begin(long baud);
size_t mrbbc_arduino_serial_write(const char *data, size_t size);
int mrbbc_arduino_serial_available(void);
int mrbbc_arduino_serial_read(void);
void mrbbc_arduino_serial_flush(void);

#ifdef __cplusplus
}
#endif
#endif
