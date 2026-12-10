mrbbc: `--no-ic` also leaves out the simple new and the tracking of instances that do not escape. Each simple new site had
a 128-byte cell in static data, which `--no-ic` (per-site caches out of RAM, for microcontrollers) did not cover: 386
sites, 47 KB of rpg-maker-clone's Wio firmware's 192 KB SRAM. The tracking only pays for that new's reuse, so it goes too:
the firmware's static RAM goes from 86,492 to 39,228 bytes and its QSPI code shrinks by 23.8 KB.
