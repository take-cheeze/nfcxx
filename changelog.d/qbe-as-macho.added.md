- `tools/qbe-as` writes Mach-O objects for macOS 11 and later (`--format=macho`, x86-64 and arm64, with compact unwind entries), and `pathb-cc.rb`
  uses it for QBE's Apple targets before `cc -c`.
