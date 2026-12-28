uop takes `QLinearConv` and the `com.microsoft` `QLinearAdd`, `QLinearAveragePool`, `QLinearGlobalAveragePool`, `QGemm` and `QLinearSoftmax`, and
`MaxPool` of int8; its ONNX reader takes opsets 11 and 12 for those graphs and resolves `auto_pad`.
