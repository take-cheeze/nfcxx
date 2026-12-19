# mrbbc: CALL_INLINE port

`bc2cpp/tools/bc2cpp/codegen_call_inline.rb` (PR #941 in bc2cpp), ported to the mrbbc lowerer at
`tools/mrbbc/mrb_lower.cpp` (`emit_inline_call`, `inline_callee`; `--no-inline-calls` turns the port off).

A direct-bound send whose callee is a small register-only body is lowered with the callee's instructions in the caller's
frame, instead of a call: no lookup, no frame of its own, no argc vector. This mirrors bc2cpp's rules
(`INLINE_CALL_MAX_INSNS = 24`, straight-line or branchy register code, mandatory parameters only, no block, no rescue):

- the callee is a program method (`sh.methods`), or a `define_method` body, with no catch table and no children;
- at most 24 instructions, no constants, no sends, no block or rescue ops; only `NOP/MOVE`, `LOAD*`, `GETIV/SETIV`,
  `GETIDX/GETIDX0/SETIDX`, `ADD/SUB/MUL/DIV/ADDI/SUBI`, the compares, `JMP*` and `RETURN`;
- the caller passes exactly the required argument count (no rest, keywords or block).

The callee's registers are mapped into the caller's frame with `Ctx::regmap` (a placeholder in the lowerer for exactly
this): the receiver's register (or `R(0)` for a self call), the argument registers (shared with the callee's parameters),
and one fresh appended register per remaining callee register (a slot the root frame sizes and the GC walks). The callee's
`ENTER` is skipped; its `RETURN` writes the call's destination register and jumps to a local `done` label.

Calls are not inlined when the caller's escape plan marked the site (`esc_blocked`), or when the call carries Float-return
or facts specialization (`c.fret_meth`, `c.fret_acc`, `c.spec_name == name`): those sites ask the callee to run its prologue
(the unboxing handshake and the facts dispatch), which inlining would bypass.

## Measured effect (optcarrot, this host)

Three sites inline (`CPU#run`'s fetch, two in `PPU#main_loop` for `update_enabled_flags_edge`), the rest of the hot path
is the PPU render/sprite methods (`render_pixel`, `evaluate_sprites_*`, `open_pattern`, `load_tiles`, ...), which are not
candidates. `direct_static_sends` drops by exactly the inlined sites (253 → 250); the 180-frame checksum is unchanged
(59662); fps parity with the inliner off on a heavily loaded host (wall-clock swings 48–137 fps run to run, so only the
callgrind figure is meaningful: -1.0% instructions in the world bc2cpp measured, 267 sites).

A Float operator request on the callee's result, the argument-facts dispatch, and the escape plan each keep their calls;
direct-bound sites that keep them inline nothing.

## Suite adjustment

`tests/mrbbc/lower/run.sh`'s static-names IR check counts direct call sites; with the inline on, the two bound branches
inline completely and the count check cannot see them, so that one structural check now runs with `--no-inline-calls`
(the check is about the binding proof, not inlining). The semantics suite (`tests/mrbbc/lower`) is at parity with the
tree before the port: only the three pre-existing Regexp failures differ from the pinned mruby.
