/* The test image's Arduino core and sketch (tests/mrbbc/wio/build.sh --arduino --elf; arduino_test.sh): stubs of the
 * functions mrbbc_arduino.c calls, which print each call on stdout (semihosting on qemu) and keep a pretend board, and a
 * main that does what a sketch does: setup() once, then loop() over and over, here three times. Each loop() runs the Ruby
 * program with mrbbc_run_status, so an uncaught error comes back as a status with its class and message (printed here), an
 * exit or exit! as MRBBC_RUN_EXIT with its status, and the next loop() runs; the last loop() halts. It also defines the
 * sketch's serial shims, with a scripted input. Only for the test: on a board the Arduino core defines the functions and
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

/* the sketch's serial shims (mrbbc_arduino.h): each write prints its bytes as a C string literal ([Serial "ab\r\n"]), so
 * the expected output shows every byte; the input is a scripted buffer that read takes one byte at a time */
static const char serial_input[] = "hi\n";
static size_t serial_pos = 0;

void mrbbc_arduino_serial_begin(long baud) { printf("[Serial.begin(%ld)]\n", baud); }
size_t mrbbc_arduino_serial_write(const char *data, size_t size) {
  size_t i;
  printf("[Serial \"");
  for (i = 0; i < size; i++) {
    unsigned char ch = (unsigned char)data[i];
    if (ch == '\r') printf("\\r");
    else if (ch == '\n') printf("\\n");
    else if (ch == '"' || ch == '\\') printf("\\%c", ch);
    else if (ch < 0x20 || ch >= 0x7f) printf("\\x%02x", ch);
    else putchar(ch);
  }
  printf("\"]\n");
  return size;
}
int mrbbc_arduino_serial_available(void) { return (int)(sizeof serial_input - 1 - serial_pos); }
int mrbbc_arduino_serial_read(void) {
  return serial_pos < sizeof serial_input - 1 ? (unsigned char)serial_input[serial_pos++] : -1;
}
void mrbbc_arduino_serial_flush(void) { printf("[Serial.flush]\n"); }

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
    switch (mrbbc_run_status(program, &ret, &error)) {
      case MRBBC_RUN_OK:
        printf("loop %d returned ", pass);
        mrbbc_print(&ret);
        break;
      case MRBBC_RUN_EXIT:
        printf("loop %d exited with status %d (%s: %s)\n", pass, mrbbc_run_exit_status(), error.kind, error.message);
        break;
      default:
        printf("loop %d raised %s: %s\n", pass, error.kind, error.message);
        break;
    }
  }
  printf("halt\n");
  return 0;
}
