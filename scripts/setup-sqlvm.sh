#!/usr/bin/env bash
# nfcast's SQLite VDBE machine (docs/notes/ast.md, "SQLite bytecode"): generates build/sqlvm/src/sqlite3_sqlvm.c, the SQLite
# amalgamation with one function added at the end of its vdbe.c part, nfcsqExec1: a copy of sqlite3VdbeExec, the bytecode
# interpreter, that runs the instruction at p->pc and the ones after it for as long as the caller's callback agrees (pCarry->cont; a
# sub-program runs to its end), then returns NFCSQ_STEPPED_RC with p->pc set to the next one. The copy is
# made from the real function by five textual replacements, each checked to apply exactly once, so the opcodes it runs are SQLite's
# own code with the version's own macros around it. lib/ast/nfcast_sqlvm_shim.c includes the result.
#
# Then builds lib/ast/nfcast_sqlvm_shim.c (which is the whole of SQLite plus the shim) into build/sqlvm/<backend>/nfcast_sqlvm_shim.o
# with nfcc. A program that uses the machine links that object and must not link another copy of SQLite.
#   NFCXX_BACKEND=pathb|gcc|qbe   (default: pathb)
#   scripts/setup-sqlvm.sh --gen-only   only generates the source
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
backend=${NFCXX_BACKEND:-pathb}
src=$root/build/sqlite/src/sqlite3.c
c_sha256=0c657666d819f261cc4007526ad57e1669de9949df7a8ea847aa284a2bf0ee52   # the pin of scripts/setup-sqlite.sh (SQLite 3.54.1)
gen=$root/build/sqlvm/src/sqlite3_sqlvm.c

sha256_of() { if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi; }
if [ ! -f "$src" ] || [ "$(sha256_of "$src")" != "$c_sha256" ]; then
  "$root/scripts/setup-sqlite.sh" --src-only   # downloads and checks the amalgamation
fi

mkdir -p "$(dirname "$gen")"
awk '
  # The definition (not the prototype, which ends in ";") up to the end of vdbe.c.
  /^SQLITE_PRIVATE int sqlite3VdbeExec\($/ { infn = 1 }
  infn && /^\/\*\*\*\*\*\*\*\*\*\*\*\*\*\* End of vdbe\.c / {
    infn = 0
    if (n_sig != 1 || n_param != 1 || n_locals != 1 || n_loop != 1 || n_ret != 1) {
      printf("setup-sqlvm: the copy of sqlite3VdbeExec did not take (%d %d %d %d %d replacements, 1 each expected)\n",
             n_sig, n_param, n_locals, n_loop, n_ret) > "/dev/stderr"
      exit 1
    }
    print "/* nfcast (scripts/setup-sqlvm.sh): sqlite3VdbeExec, copied to run one instruction. */"
    print "typedef struct nfcsq_carry NfcsqCarry;  /* lib/ast/nfcast_sqlvm_shim.h */"
    for (i = 1; i <= nfn; ++i) print fn[i]
    done = 1
  }
  {
    print
    if (!infn) next
    line = $0
    if (line == "SQLITE_PRIVATE int sqlite3VdbeExec(") { line = "static int nfcsqExec1("; ++n_sig }
    else if (line ~ /^  Vdbe \*p +\/\* The VDBE \*\/$/) { line = "  Vdbe *p, NfcsqCarry *pCarry"; ++n_param }
    else if (line ~ /^  int iCompare = 0; +\/\* Result of last comparison \*\/$/) {
      line = "  int iCompare = pCarry->iCompare; int nfcsqStepped = 0;"; ++n_locals
    }
    else if (line ~ /^  u8 resetSchemaOnFault = 0;/) line = "  u8 resetSchemaOnFault = pCarry->resetSchemaOnFault;"
    else if (line ~ /^  u32 colCacheCtr = 0;/) line = "  u32 colCacheCtr = pCarry->colCacheCtr;"
    else if (line == "  for(pOp=&aOp[p->pc]; 1; pOp++){") {
      # Between two instructions: inside a sub-program (a trigger: p->pFrame is not the frame the call started in) go on; else go on
      # while the caller (pCarry->cont, nfcast_sqlvm.cpp) says the next instruction is SQLite'"'"'s too (it syncs the registers for it).
      line = line "\n    if( nfcsqStepped ){\n      if( p->pFrame!=(VdbeFrame*)pCarry->frame0 ){\n" \
                  "        pCarry->frame_steps++; if( pCarry->sub ) pCarry->sub(p, pOp, pCarry);\n      }\n" \
                  "      else if( pCarry->cont==0 || !pCarry->cont(pCarry->ctx, (int)(pOp - aOp)) ){\n" \
                  "        p->pc = (int)(pOp - aOp); rc = NFCSQ_STEPPED_RC; goto vdbe_return;\n      }\n    }\n    nfcsqStepped = 1;"
      ++n_loop
    }
    else if (line == "  p->aCounter[SQLITE_STMTSTATUS_VM_STEP] += (int)nVmStep;") {
      line = "  pCarry->iCompare = iCompare; pCarry->colCacheCtr = colCacheCtr; pCarry->resetSchemaOnFault = resetSchemaOnFault;\n" line
      ++n_ret
    }
    fn[++nfn] = line
  }
  END { if (!done) { print "setup-sqlvm: no sqlite3VdbeExec definition found" > "/dev/stderr"; exit 1 } }
' "$src" > "$gen.$$"
mv "$gen.$$" "$gen"   # several back ends may generate it at once: each writes its own file and renames it
cp "$root/build/sqlite/src/sqlite3.h" "$(dirname "$gen")/"
echo "generated $gen"
[ "${1:-}" = "--gen-only" ] && exit 0

dest=$root/build/sqlvm/$backend
mkdir -p "$dest"
# Rebuilt when the shim, the generated source, nfcc or tools/pathb-cg (Path B's code generator) changed (compiling it takes minutes on Path B).
stamp=$(cat "$root/lib/ast/nfcast_sqlvm_shim.c" "$root/lib/ast/nfcast_sqlvm_shim.h" "$gen" | sha256sum 2>/dev/null || cat "$root/lib/ast/nfcast_sqlvm_shim.c" "$root/lib/ast/nfcast_sqlvm_shim.h" "$gen" | shasum -a 256)
stamp="${stamp%% *} $(git -C "$root" rev-parse HEAD:nfcc 2>/dev/null || echo nfcc) $(git -C "$root" rev-parse HEAD:tools/pathb-cg 2>/dev/null || echo pathb-cg)"
if [ -f "$dest/nfcast_sqlvm_shim.o" ] && [ "$(cat "$dest/stamp" 2>/dev/null)" = "$stamp" ]; then
  echo "up to date: $dest/nfcast_sqlvm_shim.o"
  exit 0
fi
rm -f "$dest/stamp"
NFCXX_BACKEND=$backend "$root/nfcc" -c -O2 -I "$(dirname "$gen")" "$root/lib/ast/nfcast_sqlvm_shim.c" -o "$dest/nfcast_sqlvm_shim.o" \
  -DSQLITE_THREADSAFE=1 -DSQLITE_DQS=0
echo "$stamp" > "$dest/stamp"
echo "built $dest/nfcast_sqlvm_shim.o"
