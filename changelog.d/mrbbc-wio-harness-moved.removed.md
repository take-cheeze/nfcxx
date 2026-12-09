- The Wio Terminal's Arduino binding and its build and test scripts (`tests/mrbbc/wio/`: `mrbbc_arduino.c`, `build.sh`,
  `arduino_test.sh`) moved to rpg-maker-clone's `app/wio/mrbbc/`, which runs the test in CI. The Cortex-M4F start-up,
  linker script and qemu runner stay as `tests/mrbbc/cortex-m4/` (`cortex-m4.ld`; `MRBBC_M4_STACK`,
  `MRBBC_QEMU_TIMEOUT`), and `tests/mrbbc/lower/run.sh`'s `MRBBC_TARGET=wio` is now `MRBBC_TARGET=cortex-m4`.
