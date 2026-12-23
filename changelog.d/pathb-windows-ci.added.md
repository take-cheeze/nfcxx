- CI runs Path B for Windows x64 under Wine (`.github/workflows/pathb-windows.yml`): `tests/pathb-windows/run.sh` and
  `tests/poly/win32.sh`. The win64 case of the Emulators workflow runs too: it was skipped, for want of a `wine` on PATH.
