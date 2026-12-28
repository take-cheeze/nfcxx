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
  sha256 "ae01d14fb7171d55df92b44292f2862fe415b6405945caaa7929b71f74d2ccf2"
  allowed "../.lake/packages/doppio/tools/asmread/allowed-instructions.tsv"
  outside ["abort"]

end ProvedCode.Text
