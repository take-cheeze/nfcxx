- Haskell inputs: a package's C sources (`c-sources`, installed as `cbits/`) are now compiled and linked. The driver takes
  the packages' include directories, C files and link options from the C command mhs itself would run, through a recording
  `CC` (`scripts/nfcc-hs-record.rb`). The setup installs `cpu` as an example; `tests/hs/run.sh` case 11.
