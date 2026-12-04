/* The Arduino API for a Ruby program lowered by tools/mrbbc (mrbbc_arduino.h; docs/notes/mrbbc-pathb.md, "An Arduino sketch
 * for the Wio"): native methods (mrbrt.h, MRBBC_NATIVE_ID_BASE) that call the Arduino core's C functions. The core (the
 * Seeed SAMD core of the Wio Terminal) defines them with C linkage; the test image links tests/mrbbc/wio/arduino_stubs.c
 * instead. C99.
 *
 * The Ruby side: the Arduino C API's own names, as GR-CITRUS's mruby firmware has them (a call without a receiver:
 * pinMode(LED_BUILTIN, OUTPUT)), and the same as module functions and constants of the module Arduino, as mruby-arduino
 * has them (Arduino.digitalWrite(Arduino::LED_BUILTIN, Arduino::HIGH)). Each argument is an Integer (TypeError otherwise);
 * digitalRead, analogRead, millis and micros return an Integer, the others nil. The constants are the SAMD core's values;
 * -DMRBBC_ARDUINO_LED_BUILTIN=n (and _HIGH, _LOW, _INPUT, _OUTPUT, _INPUT_PULLUP) set them for another core or board. */
#include <stdint.h>
#include <stdio.h>

#include "mrbbc_arduino.h"

#ifndef MRBBC_ARDUINO_HIGH
#define MRBBC_ARDUINO_HIGH 1
#endif
#ifndef MRBBC_ARDUINO_LOW
#define MRBBC_ARDUINO_LOW 0
#endif
#ifndef MRBBC_ARDUINO_INPUT
#define MRBBC_ARDUINO_INPUT 0
#endif
#ifndef MRBBC_ARDUINO_OUTPUT
#define MRBBC_ARDUINO_OUTPUT 1
#endif
#ifndef MRBBC_ARDUINO_INPUT_PULLUP
#define MRBBC_ARDUINO_INPUT_PULLUP 2
#endif
#ifndef MRBBC_ARDUINO_LED_BUILTIN
#define MRBBC_ARDUINO_LED_BUILTIN 13 /* the Wio Terminal's blue LED (PIN_LED_13 of the Seeed variant) */
#endif

/* the Arduino core's functions (ArduinoCore-samd's wiring_digital.h, wiring_analog.h and delay.h declare them extern "C") */
extern void pinMode(uint32_t pin, uint32_t mode);
extern void digitalWrite(uint32_t pin, uint32_t value);
extern int digitalRead(uint32_t pin);
extern int analogRead(uint32_t pin);
extern void analogWrite(uint32_t pin, uint32_t value);
extern void delay(unsigned long ms);
extern unsigned long millis(void);
extern unsigned long micros(void);

enum { A_PIN_MODE, A_DIGITAL_WRITE, A_DIGITAL_READ, A_ANALOG_READ, A_ANALOG_WRITE, A_DELAY, A_MILLIS, A_MICROS, A_COUNT };

static const struct { const char *name; long argc; } methods[A_COUNT] = {
    {"pinMode", 2}, {"digitalWrite", 2}, {"digitalRead", 1}, {"analogRead", 1},
    {"analogWrite", 2}, {"delay", 1}, {"millis", 0}, {"micros", 0},
};

static const struct { const char *name; long value; } constants[] = {
    {"HIGH", MRBBC_ARDUINO_HIGH},     {"LOW", MRBBC_ARDUINO_LOW},
    {"INPUT", MRBBC_ARDUINO_INPUT},   {"OUTPUT", MRBBC_ARDUINO_OUTPUT},
    {"INPUT_PULLUP", MRBBC_ARDUINO_INPUT_PULLUP}, {"LED_BUILTIN", MRBBC_ARDUINO_LED_BUILTIN},
};

/* argument i of the call (argv[0] is self) as the unsigned 32-bit value the core takes */
static uint32_t int_arg(const MV *argv, long i) {
  int64_t v = 0;
  if (!mrbbc_int_read(&argv[i], &v)) {
    char msg[160];
    snprintf(msg, sizeof msg, "wrong argument type %s (expected Integer)", mrbbc_type_name(&argv[i]));
    mrbbc_raise("TypeError", msg);
  }
  return (uint32_t)v;
}

static int arduino_hook(int id, MV *ret, MV *argv, MV *blk, long argc) {
  int k = id - MRBBC_NATIVE_ID_BASE;
  (void)blk;
  if (k < 0 || k >= A_COUNT) return 0;
  if (argc != methods[k].argc) {
    char msg[96];
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld)", argc, methods[k].argc);
    mrbbc_raise("ArgumentError", msg);
  }
  mrbbc_set_nil(ret);
  switch (k) {
    case A_PIN_MODE: pinMode(int_arg(argv, 1), int_arg(argv, 2)); break;
    case A_DIGITAL_WRITE: digitalWrite(int_arg(argv, 1), int_arg(argv, 2)); break;
    case A_DIGITAL_READ: mrbbc_int_new(ret, digitalRead(int_arg(argv, 1))); break;
    case A_ANALOG_READ: mrbbc_int_new(ret, analogRead(int_arg(argv, 1))); break;
    case A_ANALOG_WRITE: analogWrite(int_arg(argv, 1), int_arg(argv, 2)); break;
    case A_DELAY: delay(int_arg(argv, 1)); break;
    case A_MILLIS: mrbbc_int_new(ret, (long long)millis()); break;
    case A_MICROS: mrbbc_int_new(ret, (long long)micros()); break;
  }
  return 1;
}

void mrbbc_arduino_init(void) {
  static int done = 0;
  MV mod, top, value;
  size_t i;
  if (done) return;
  done = 1;
  mrbbc_set_native_hook(arduino_hook);
  mrbbc_object_class(&top);
  mrbbc_module(&mod, &top, "Arduino", &top);
  for (i = 0; i < (size_t)A_COUNT; i++) {
    int id = MRBBC_NATIVE_ID_BASE + (int)i;
    mrbbc_def(methods[i].name, id, methods[i].argc, methods[i].argc, 0);
    mrbbc_def_singleton(&mod, methods[i].name, id, methods[i].argc, methods[i].argc, 0);
  }
  for (i = 0; i < sizeof constants / sizeof constants[0]; i++) {
    mrbbc_int_new(&value, constants[i].value);
    mrbbc_setconst_object(constants[i].name, &value);
    mrbbc_setconst(&mod, constants[i].name, &value);
  }
}
