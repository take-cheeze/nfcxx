module

public import AsmRead

@[expose] public section

/-!
The assembly under `asm/`, read into Kraken's directives by Doppio's reader. `asm_text_open` checks the sha256 of
`asm/MANIFEST` (and through it of every file), refuses every line outside the narrow dialect it knows and every
instruction form that is not in Doppio's allowed list, and declares `Small.fn.<file>` : the directives of each file.
`abort` is the one name the files call that they do not define.
-/

namespace ProvedCode.Text

asm_text_open Small from "../asm/MANIFEST"
  sha256 "a3d747ca27ae7787ac5f44b5849dfc57434aa82ce4d42bbfe59356ba18299457"
  allowed "../.lake/packages/doppio/tools/asmread/allowed-instructions.tsv"
  outside ["abort"]

end ProvedCode.Text
