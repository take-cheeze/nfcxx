- The Wio Terminal's Arduino binding has `Serial` (also `Arduino::Serial`): `Serial.begin`, `print` and `println` (Ruby's
  `to_s` text; `println` ends the line with `"\r\n"`), `write` (a byte or a String), `available`, `read` (-1 when empty)
  and `flush`, through five `extern "C"` shims the sketch defines with the core's `Serial`
  (`mrbbc_arduino_serial_begin`, `_write`, `_available`, `_read`, `_flush`; weak no-op defaults in `mrbbc_arduino.c`).
  `Kernel#exit` and `exit!` no longer stop a sketch: under `mrbbc_run_status` they end the run, which returns the new
  `MRBBC_RUN_EXIT` (2) with `SystemExit` in the error and the status in `mrbbc_run_exit_status()`; `exit` runs the
  `ensure` clauses it leaves, `exit!` none. `exit!` is now lowered (hosted, it ends the process with `_Exit`); hosted
  `exit` is unchanged. A self call of `print` or `puts` stays the Kernel method when the name is a native method.
  `tests/mrbbc/wio/arduino_test.sh` adds `arduino/serial.rb`.
