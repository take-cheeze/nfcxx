import Autograd

/-!
`onnx_autograd FILE`: print the gradient of the forward program in FILE (format in `Autograd/Text.lean`).

The instructions come from `Nfcxx.Autograd.backward`, the function `Nfcxx.Autograd.backward_correct` is about.
Exit status: 0, 1 when the program is refused (the reason is on stderr), 2 on a usage error.
-/

def main (args : List String) : IO UInt32 := do
  match args with
  | [file] =>
    match Nfcxx.Autograd.differentiate (← IO.FS.readFile file) with
    | .ok lines =>
      IO.println ("\n".intercalate lines)
      return 0
    | .error e =>
      IO.eprintln ("onnx_autograd: " ++ e)
      return 1
  | _ =>
    IO.eprintln "usage: onnx_autograd FILE"
    return 2
