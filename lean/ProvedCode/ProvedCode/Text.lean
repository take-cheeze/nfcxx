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
  sha256 "a7f8f6535e91ca0764c4b7ba4f63e48cc7e4adb12d4c1a0a44a2470a874e5142"
  allowed "../.lake/packages/doppio/tools/asmread/allowed-instructions.tsv"
  outside ["abort"]

end ProvedCode.Text
