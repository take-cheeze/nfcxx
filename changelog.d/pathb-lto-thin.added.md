- Path B `-flto=thin`: the link does not merge the units. Each is compiled by itself, with copies of the small functions it
  calls of the other units for its inliner (`scripts/pathb-lto-thin.rb`), the compiles side by side. `NFCXX_LTO_CACHE=DIR`
  keeps each unit's object under the hash of its module, so a link after a change compiles only the units the change
  reaches (Lua's 33 units: 7 s, 0.6 s from the cache). `docs/notes/pathb-lto.md`, "Thin".
