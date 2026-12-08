#!/usr/bin/env ruby
# frozen_string_literal: true
require "tmpdir"
require_relative "../../../scripts/uopgen/targets/axera_axmodel"

AX = UopGen::AxeraAxmodel
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

def check_raises(msg)
  $checks += 1
  raised = false
  begin
    yield
  rescue AX::Error
    raised = true
  end
  abort "FAIL: expected UopGen::AxeraAxmodel::Error (#{msg})" unless raised
end

# 1. Varint roundtrip
[0, 1, 127, 128, 300, 16_384, 1_000_000].each do |v|
  enc = AX.encode_varint(v)
  dec, pos = AX.decode_varint(enc, 0)
  check(dec == v && pos == enc.bytesize, "varint roundtrip #{v}")
end

# 2. Build synthetic neu mode .axmodel, inspect, patch (including length-changing mcode + npu_params)
orig_params = [0, 1, 2, 3, 4, 5, 6, 7].pack("V*")
orig_mcode = "\xde\xad\xbe\xef".b * 16
model = AX.build_synthetic_model(
  op_type: "neu mode",
  initializers: { "npu_params" => orig_params, "node0_b0_neu" => orig_mcode, "npu_dyn_params" => "".b }
)

info = AX.inspect_model(model)
check(info[:op_types] == ["neu mode"], "inspect op_types")
check(info[:initializers]["npu_params"][:raw_data] == orig_params && info[:initializers]["npu_params"][:dims] == [32], "inspect npu_params")
check(info[:initializers]["node0_b0_neu"][:raw_data] == orig_mcode, "inspect mcode")

new_params = [7, 6, 5, 4, 3, 2, 1, 0].pack("V*")
new_mcode = "\xca\xfe".b * 64 # length changed: 64 -> 128 bytes
patched = AX.patch_initializers(model, { "npu_params" => new_params, "node0_b0_neu" => new_mcode })
info2 = AX.inspect_model(patched)
check(info2[:initializers]["npu_params"][:raw_data] == new_params, "patched npu_params")
check(info2[:initializers]["node0_b0_neu"][:raw_data] == new_mcode && info2[:initializers]["node0_b0_neu"][:dims] == [128], "patched length-changed mcode + dims")
check(info2[:initializers]["npu_dyn_params"][:raw_data] == "".b, "untouched initializer preserved")
check_raises("missing initializer") { AX.patch_initializers(model, { "no_such" => "\x00".b }) }

# 3. .axmodel.gz read/write roundtrip via Ruby stdlib Zlib
Dir.mktmpdir do |dir|
  gz_path = File.join(dir, "test.axmodel.gz")
  AX.write_file(gz_path, patched)
  reloaded = AX.read_file(gz_path)
  check(reloaded == patched, ".axmodel.gz write/read roundtrip")
end

puts "tests/uop/axera/test_axmodel.rb: #{$checks} checks passed"
