- optcarrot's native route (`tests/bc2cpp/run_optcarrot.sh` with `SCRIPT_WORLD_BACKEND=mrbbc`) now also runs from a world
  image. The boot, which includes `Optcarrot::NES.new` reading the ROM and building the emulator's tables, runs once in
  nfcast-rb until `Optcarrot::NES#run` starts. A second executable, with the image linked in, starts at `NES#run` and must
  give the same video checksum. One frame starts in about 75 ms from the 9 MB image, against about 200 ms when booted.
  `OPTCARROT_MRBBC_IMAGE=0` leaves the image out.
- `scripts/mrbbc-world-image.rb --embed` writes the image's bytes as C string literals. optcarrot's image compiles in
  under a second, where the list of numbers took 12 s.
- `ScriptWorldMrbbcBuild.build` takes `ir:`, an IR already lowered (a world image's), and `extra_c:`, C files to link in.
