import Vision

/-!
`vision_onnx "H W" FILTER...`: ffmpeg and OpenCV filters as ONNX nodes. The request and the answer are described in
`Vision/Text.lean`.
-/

def main (args : List String) : IO UInt32 := do
  let a := Nfcxx.Vision.answer ("\n".intercalate args)
  IO.println a
  return if "error".isPrefixOf a then 1 else 0
