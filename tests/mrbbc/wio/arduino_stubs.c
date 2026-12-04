/* The test image's Arduino core and sketch (tests/mrbbc/wio/build.sh --arduino --elf; arduino_test.sh): stubs of the
 * functions mrbbc_arduino.c calls, which print each call on stdout (semihosting on qemu) and keep a pretend board, and a
 * main that does what a sketch does: setup() once, then loop() over and over, here three times. Each loop() runs the Ruby
 * program with mrbbc_run_status, so an uncaught error comes back as a status with its class and message (printed here) and
 * the next loop() runs; the last loop() halts. Only for the test: on a board the Arduino core defines the functions and
 * the sketch is the one of docs/notes/mrbbc-pathb.md. C99. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mrbbc_arduino.h"

extern void mrb_irep_0(MV *ret);

/* the pretend board: 64 pins, each with its mode and its level; a clock that only delay advances */
static uint32_t modes[64], levels[64];
static unsigned long now_us = 0;

static uint32_t pin_index(uint32_t pin) { return pin < 64 ? pin : 63; }

void pinMode(uint32_t pin, uint32_t mode);
void digitalWrite(uint32_t pin, uint32_t value);
int digitalRead(uint32_t pin);
int analogRead(uint32_t pin);
void analogWrite(uint32_t pin, uint32_t value);
void delay(unsigned long ms);
unsigned long millis(void);
unsigned long micros(void);

void pinMode(uint32_t pin, uint32_t mode) {
  printf("[pinMode(%lu, %lu)]\n", (unsigned long)pin, (unsigned long)mode);
  modes[pin_index(pin)] = mode;
  if (mode == 2) levels[pin_index(pin)] = 1; /* INPUT_PULLUP reads HIGH */
}
void digitalWrite(uint32_t pin, uint32_t value) {
  printf("[digitalWrite(%lu, %lu)]\n", (unsigned long)pin, (unsigned long)value);
  levels[pin_index(pin)] = value;
}
int digitalRead(uint32_t pin) {
  int v = (int)levels[pin_index(pin)];
  printf("[digitalRead(%lu) = %d]\n", (unsigned long)pin, v);
  return v;
}
int analogRead(uint32_t pin) {
  int v = (int)(100 * pin + 412); /* A0 reads 412 */
  printf("[analogRead(%lu) = %d]\n", (unsigned long)pin, v);
  return v;
}
void analogWrite(uint32_t pin, uint32_t value) {
  printf("[analogWrite(%lu, %lu)]\n", (unsigned long)pin, (unsigned long)value);
}
void delay(unsigned long ms) {
  printf("[delay(%lu)]\n", ms);
  now_us += ms * 1000;
}
unsigned long millis(void) { return now_us / 1000; }
unsigned long micros(void) { return now_us + 250; } /* 250 us past the last millisecond */

/* the program under the binding (mrbbc_arduino_init needs the collector on: it runs in mrbbc_run_status's entry) */
static void program(MV *ret) {
  mrbbc_arduino_init();
  mrb_irep_0(ret);
}

int main(int argc, char **argv) {
  MrbbcCallError error;
  int pass;
  (void)argc;
  mrbbc_progname = argv[0];
  printf("setup\n");
  for (pass = 1; pass <= 3; pass++) {
    MV ret = {0};
    printf("loop %d\n", pass);
    if (mrbbc_run_status(program, &ret, &error)) {
      printf("loop %d returned ", pass);
      mrbbc_print(&ret);
    } else {
      printf("loop %d raised %s: %s\n", pass, error.kind, error.message);
    }
  }
  printf("halt\n");
  return 0;
}
