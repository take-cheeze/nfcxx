- nfld takes more of mold's options: `-x`/`--discard-all`, `--hash-style=none`, `--section-align`, `--spare-program-headers`,
  `--noinhibit-exec`, `--error-rwx-segments`, `--ignore-data-address-equality`, `-z start-stop-visibility=hidden`,
  `-z execstack-if-needed` and `-z separate-loadable-segments`. `--mmap-output-file` was read as `-m` and failed.
