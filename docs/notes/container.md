# nfcxx container: Linux programs on a Mac

`nfcxx container [OPTION]... COMMAND...` runs a command in an arm64 Linux VM of Apple's
[container](https://github.com/apple/container) tool, on an Apple silicon Mac (`scripts/nfcxx-container.rb`). The current
directory is mounted read-write at the same path and is the working directory; the VM is removed when the command ends.
The command's exit status is nfcxx's.

```
nfcxx container make                                   # any command of the image
nfcxx container nix run nixpkgs#hello                  # nfcxx nix, in the VM
nfcxx container --x11 xeyes                            # a window through XQuartz
nfcxx container --wayland foot                         # a window through waypipe and Cocoa-Way
nfcxx container --cpus 8 --memory 16G -v /data:/data make
```

`container system start` must have run. The image (`scripts/nfcxx-container.dockerfile`, Ubuntu 24.04) is built at the first
use and again when that file changes, or with `--rebuild`.

## nix

`nix` and the other old command names run `nfcxx nix` (`nix.md`). Two volumes are attached for them: `nfcxx-nix` (the store
and the caches) and `nfcxx-nix-build` (mounted over the tree's `build/`, so that the Linux build of `tools/nix` does not
touch the Mac's). A volume is a disk of the VM: only one command at a time can use them. `container volume delete
nfcxx-nix nfcxx-nix-build` starts over. What Nix builds is Linux software.

A flake in the current directory is the Mac's own files: `flake.lock` and `result` are written there. In a git repository
the top of the tree and, for a worktree, the repository's `.git` are mounted too, writable: Nix writes `flake.lock` at
the top and records it in the index. A flake elsewhere, or a `path:` input outside those, needs `-v DIR:DIR`. `result` points into the store on the
volume (`/nix-data/store/nix/store/...`): a later command in the VM can follow it, the Mac cannot.

## Windows

`container` has no display support, and a VM cannot connect to a Unix socket on the Mac (a socket file in a mounted
directory does not connect either). `scripts/nfcxx-container-mux.rb` listens on a socket in the VM and carries its
connections over the pipes of `container exec -i` to the Mac's socket, so nothing listens on the network for it. There is
no GPU in the VM: programs draw with the processor.

`--x11` needs XQuartz (`brew install --cask xquartz`) and starts it. XQuartz wants its cookie, which goes to the VM's
`/dev/shm` as with `ssh -X`. Every program in the VM then has all of the X server: it can read the keys typed into other X
windows. Use it for programs you trust.

`--wayland` needs `waypipe` and, unless `WAYLAND_DISPLAY` and `XDG_RUNTIME_DIR` name another compositor, Cocoa-Way
(`brew install J-x-Z/tap/waypipe-darwin J-x-Z/tap/cocoa-way`, third-party). Cocoa-Way is started when it is not running and
stays in the menu bar. Both ends of waypipe are given `--compress lz4`: the image's version (0.8.6) and the Mac's differ in
the default. Tried with waypipe 0.11.2 and Cocoa-Way 2.1.3.

## Tests

`tests/container/run.sh` checks the socket relay, with both ends on one machine. The VM, XQuartz and Cocoa-Way have no test
in CI.
