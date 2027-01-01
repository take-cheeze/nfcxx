# nfcast-node: Node.js built-ins over nfcast-js

A spike of what running Node code on the nfcast-js engine (`lib/ast/js`) takes. `src/prelude.js` is the
JavaScript side: the CommonJS and ES module loaders, `package.json` resolution (`exports`, `imports`, `main`),
and the built-in modules. `src/host.cpp` is the C++ side, which links the engine with libuv, OpenSSL and
http_parser, and provides the natives the prelude calls. The engine itself is unchanged.

## Build and test

    sudo apt-get install libuv1-dev libssl-dev libhttp-parser-dev
    tools/nfcast-js-node/build.sh
    tools/nfcast-js-node/run_tests.sh          # each test under Node 22 and nfcast-node, stdout compared
    tools/nfcast-js-node/sweep.sh              # loads npm's own packages (sweep/pkgs.txt)

`NODE` selects the Node binary to compare against, `NFCAST_NM` the package tree the app tests load from.
Node 22 is required for the comparison: the tests print what Node prints.

## What runs

- Loaders: CommonJS with `require`, `module.exports`, `exports` conditions, `node_modules` walk-up, `index.js`
  and `index.json`; ES modules with `import`/`export`; CJS from ESM with named exports; `#specifier` `imports`.
- `fs` (sync, callback, promises, `realpath`, `constants`), `path`, `events`, `process` (`env`, `argv`,
  `exit`, `exitCode`, `nextTick`, `umask`, `on`), `timers` and `timers/promises`, `util`, `url`, `os`,
  `stream`, `module`, `buffer` (`Buffer` as a `Uint8Array` subclass), `string_decoder`, `tty` (`isatty`),
  `crypto` (digests and HMAC through OpenSSL, `getrandom` for random bytes), `assert`, `constants`.
- `zlib`: deflate, gzip, raw, and their inflaters, through the system's `libz.so.1`, opened with `dlopen` as
  `scripts/nfld-codec.c` does. Without the library the calls throw; nothing is linked against zlib.
- `child_process`: `spawn`, `exec`, `execFile` with pipes, stdin, signals and `cwd`/`env`, and the synchronous
  `spawnSync`, `execSync`, `execFileSync`. Children are `uv_spawn` processes; `spawnSync` runs its own loop.
- `_http_common.parseRequest`: the request line and headers read by http_parser, linked as `tools/phpfe` does.
  It is the parsing step only; there is no `http` server.

## Not yet

`http` and `net` (sockets and a server), `vm`, `readline`, `dns`, and `fork` (no IPC channel). Those are the modules
the sweep still reports as missing, and are listed in `sweep/results.txt`.

Buffer and util.inspect are subsets: write range checks and Node's column layout are missing.
