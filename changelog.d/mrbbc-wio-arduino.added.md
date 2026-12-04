- A Ruby program lowered by mrbbc runs as an Arduino sketch on the Wio Terminal: `mrbbc_run_status(entry, &ret, &error)`
  runs it like `mrbbc_run` but hands an uncaught error back as a status with its class and message (`MrbbcCallError`)
  instead of printing it and calling `exit(1)`, so a sketch's `loop()` can report it, run again or halt (`mrbbc_run` and
  the hosted drivers are unchanged). New `tests/mrbbc/wio/mrbbc_arduino.c` binds `pinMode`, `digitalWrite`, `digitalRead`,
  `analogRead`, `analogWrite`, `delay`, `millis` and `micros` as native methods, callable without a receiver or as
  `Arduino.pinMode(...)`, with `HIGH`, `LOW`, `INPUT`, `OUTPUT`, `INPUT_PULLUP` and the Wio's `LED_BUILTIN` at the top level
  and in `Arduino`; `tests/mrbbc/wio/build.sh --arduino` builds a program with it. `tests/mrbbc/wio/arduino_test.sh` runs a
  blink sketch on qemu against stubs of the core. Native methods' owners are kept apart from the program's, so the first
  one no longer grows the runtime's owner table to 16384 entries (80 KB).
