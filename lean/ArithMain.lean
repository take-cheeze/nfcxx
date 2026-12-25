import Arith

/-!
`proved_arith REQUEST`: one request to the library entry `Nfcxx.provedCall` (`Arith/Text.lean`), answered on stdout. A
`/` in REQUEST stands for a line end.
-/

def main (args : List String) : IO UInt32 := do
  for a in args do
    IO.println (Nfcxx.provedCall ("\n".intercalate (a.splitOn "/")))
  return 0
