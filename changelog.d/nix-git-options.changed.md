- `nfcxx nix`: `fetchGit` leaves out what `.gitattributes` marks `export-ignore`, and `fetchTree` fetches Git repositories shallowly, as stock Nix
  does; hashes of such trees change. Files of submodules are taken as committed, without line-end conversion.
- mrbbc: `FileUtils.cp` onto an existing file keeps that file's mode, as in Ruby (hosted runtime on libuv).
