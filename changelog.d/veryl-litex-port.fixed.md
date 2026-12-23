- `tests/veryl/litex/run.sh` opens the serial port before it loads the SoC. Opened in the middle of the BIOS's banner, the Tang
  Nano 20K's USB serial bridge could stop until the board was plugged in again.
