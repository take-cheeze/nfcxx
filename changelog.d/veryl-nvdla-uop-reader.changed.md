`scripts/onnx-nvdla.rb` reads models with uop's importer (`hir`), so the FPGA converter and uop's back ends take the same graphs; models with
`QLinear*` operators are still read by its own reader.
