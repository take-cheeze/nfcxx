/* The Arduino API for a Ruby program lowered by tools/mrbbc (mrbbc_arduino.h; docs/notes/mrbbc-pathb.md, "An Arduino sketch
 * for the Wio"): native methods (mrbrt.h, MRBBC_NATIVE_ID_BASE) that call the Arduino core's C functions. The core (the
 * Seeed SAMD core of the Wio Terminal) defines them with C linkage; the test image links tests/mrbbc/wio/arduino_stubs.c
 * instead. C99.
 *
 * The Ruby side: the Arduino C API's own names, as GR-CITRUS's mruby firmware has them (a call without a receiver:
 * pinMode(LED_BUILTIN, OUTPUT)), and the same as module functions and constants of the module Arduino, as mruby-arduino
 * has them (Arduino.digitalWrite(Arduino::LED_BUILTIN, Arduino::HIGH)). Each argument is an Integer (TypeError otherwise);
 * digitalRead, analogRead, millis and micros return an Integer, the others nil. The constants are the SAMD core's values;
 * -DMRBBC_ARDUINO_LED_BUILTIN=n (and _HIGH, _LOW, _INPUT, _OUTPUT, _INPUT_PULLUP) set them for another core or board.
 *
 * Serial (also Arduino::Serial) is a module whose module functions call the serial shims of mrbbc_arduino.h, which the
 * sketch defines with the core's Serial (C++): Serial.begin(baud) (nil), Serial.print(x) and Serial.println(x) (x's to_s,
 * as Ruby's print makes it: nil is "", a Symbol its name, a Float mruby's text; println ends it with "\r\n", and takes no
 * argument for the line end alone), Serial.write(byte or String) (an Integer is one byte, its low 8 bits; a String its
 * bytes), each returning the count of bytes the shim took, Serial.available (an Integer), Serial.read (a byte, or -1 when
 * none is there) and Serial.flush (nil). */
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

/* the serial shims' defaults, for a sketch that defines none (mrbbc_arduino.h): a definition in the sketch takes their place */
__attribute__((weak)) void mrbbc_arduino_serial_begin(long baud) { (void)baud; }
__attribute__((weak)) size_t mrbbc_arduino_serial_write(const char *data, size_t size) {
  (void)data;
  (void)size;
  return 0;
}
__attribute__((weak)) int mrbbc_arduino_serial_available(void) { return 0; }
__attribute__((weak)) int mrbbc_arduino_serial_read(void) { return -1; }
__attribute__((weak)) void mrbbc_arduino_serial_flush(void) {}

/* the functions (methods of Object and module functions of Arduino), then Serial's module functions (A_SERIAL on) */
enum {
  A_PIN_MODE, A_DIGITAL_WRITE, A_DIGITAL_READ, A_ANALOG_READ, A_ANALOG_WRITE, A_DELAY, A_MILLIS, A_MICROS,
  A_SERIAL, S_BEGIN = A_SERIAL, S_PRINT, S_PRINTLN, S_WRITE, S_AVAILABLE, S_READ, S_FLUSH, A_COUNT
};

static const struct { const char *name; long min, max; } methods[A_COUNT] = {
    {"pinMode", 2, 2}, {"digitalWrite", 2, 2}, {"digitalRead", 1, 1}, {"analogRead", 1, 1},
    {"analogWrite", 2, 2}, {"delay", 1, 1}, {"millis", 0, 0}, {"micros", 0, 0},
    {"begin", 1, 1}, {"print", 1, 1}, {"println", 0, 1}, {"write", 1, 1},
    {"available", 0, 0}, {"read", 0, 0}, {"flush", 0, 0},
};

static const struct { const char *name; long value; } constants[] = {
    {"HIGH", MRBBC_ARDUINO_HIGH},     {"LOW", MRBBC_ARDUINO_LOW},
    {"INPUT", MRBBC_ARDUINO_INPUT},   {"OUTPUT", MRBBC_ARDUINO_OUTPUT},
    {"INPUT_PULLUP", MRBBC_ARDUINO_INPUT_PULLUP}, {"LED_BUILTIN", MRBBC_ARDUINO_LED_BUILTIN},
};

static void type_error(const MV *v, const char *expected) {
  char msg[160];
  snprintf(msg, sizeof msg, "wrong argument type %s (expected %s)", mrbbc_type_name(v), expected);
  mrbbc_raise("TypeError", msg);
}

/* argument i of the call (argv[0] is self) as an Integer */
static int64_t int_arg64(const MV *argv, long i) {
  int64_t v = 0;
  if (!mrbbc_int_read(&argv[i], &v)) type_error(&argv[i], "Integer");
  return v;
}

/* argument i of the call as the unsigned 32-bit value the core takes */
static uint32_t int_arg(const MV *argv, long i) { return (uint32_t)int_arg64(argv, i); }

/* Serial.print(x) and println(x) (argc 1) or println (argc 0): x's to_s, made in ret (a root: the caller's register), then
 * "\r\n" for println; ret is the count of bytes the shim took. 0 when a to_s of the program's left the call (a break or a
 * return through it), with ret untouched by the write. */
static int serial_print(MV *ret, const MV *argv, long argc, int newline) {
  long long count = 0;
  if (argc == 1) {
    const char *p;
    long n;
    mrbbc_str_new(ret, "", 0);
    mrbbc_strcat(ret, &argv[1]);
    if (mrbbc_unwinding()) return 0;
    if (mrbbc_str_view(ret, &p, &n) && n > 0) count += (long long)mrbbc_arduino_serial_write(p, (size_t)n);
  }
  if (newline) count += (long long)mrbbc_arduino_serial_write("\r\n", 2);
  mrbbc_int_new(ret, count);
  return 1;
}

/* Serial.write(x): an Integer is one byte (its low 8 bits, as Arduino's write(uint8_t)), a String its bytes */
static void serial_write(MV *ret, const MV *arg) {
  const char *p;
  long n;
  int64_t v;
  size_t count = 0;
  if (mrbbc_int_read(arg, &v)) {
    char byte = (char)(uint8_t)v;
    count = mrbbc_arduino_serial_write(&byte, 1);
  } else if (mrbbc_str_view(arg, &p, &n)) {
    if (n > 0) count = mrbbc_arduino_serial_write(p, (size_t)n);
  } else {
    type_error(arg, "Integer or String");
  }
  mrbbc_int_new(ret, (long long)count);
}

static int arduino_hook(int id, MV *ret, MV *argv, MV *blk, long argc) {
  int k = id - MRBBC_NATIVE_ID_BASE;
  (void)blk;
  if (k < 0 || k >= A_COUNT) return 0;
  if (argc < methods[k].min || argc > methods[k].max) {
    char msg[96];
    if (methods[k].min == methods[k].max)
      snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld)", argc, methods[k].min);
    else
      snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld..%ld)", argc, methods[k].min,
               methods[k].max);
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
    case S_BEGIN: mrbbc_arduino_serial_begin((long)int_arg64(argv, 1)); break;
    case S_PRINT: serial_print(ret, argv, argc, 0); break;
    case S_PRINTLN: serial_print(ret, argv, argc, 1); break;
    case S_WRITE: serial_write(ret, &argv[1]); break;
    case S_AVAILABLE: mrbbc_int_new(ret, mrbbc_arduino_serial_available()); break;
    case S_READ: mrbbc_int_new(ret, mrbbc_arduino_serial_read()); break;
    case S_FLUSH: mrbbc_arduino_serial_flush(); break;
  }
  return 1;
}

void mrbbc_arduino_init(void) {
  static int done = 0;
  MV mod, top, serial, value;
  size_t i;
  if (done) return;
  done = 1;
  mrbbc_set_native_hook(arduino_hook);
  mrbbc_object_class(&top);
  mrbbc_module(&mod, &top, "Arduino", &top);
  for (i = 0; i < (size_t)A_SERIAL; i++) {
    int id = MRBBC_NATIVE_ID_BASE + (int)i;
    mrbbc_def(methods[i].name, id, methods[i].min, methods[i].max, 0);
    mrbbc_def_singleton(&mod, methods[i].name, id, methods[i].min, methods[i].max, 0);
  }
  for (i = 0; i < sizeof constants / sizeof constants[0]; i++) {
    mrbbc_int_new(&value, constants[i].value);
    mrbbc_setconst_object(constants[i].name, &value);
    mrbbc_setconst(&mod, constants[i].name, &value);
  }
  mrbbc_module(&serial, &top, "Serial", &top);
  for (i = (size_t)A_SERIAL; i < (size_t)A_COUNT; i++)
    mrbbc_def_singleton(&serial, methods[i].name, MRBBC_NATIVE_ID_BASE + (int)i, methods[i].min, methods[i].max, 0);
  mrbbc_setconst(&mod, "Serial", &serial);
}
