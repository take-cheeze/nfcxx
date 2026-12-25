#!/usr/bin/env ruby
# frozen_string_literal: true
# onnx-remote-compiler command for v68+ cDSPs with nfcxx's own code generator instead of the tinygrad fork (compile_v69.sh):
# an ONNX model onnxsim has simplified (int4 weights as com.microsoft::MatMulNBits: onnxsim.fuse_dequantize_matmul_nbits) ->
# a standalone DSP program, packed as a `tghx-<arch>` artifact for onnx-remote-hexagon-worker.
#
#   compile_nfcxx.rb INPUT.onnx OUTPUT.tghx [MANIFEST.json] [--arch v68] [--keep DIR] [--keep-hmx] [--kv16]
#   (--kv16: the KV caches in fp16 and in the attention kernel's own layout; the host may only send them as zeros, or empty)
#   (--keep-hmx: VTCM and the HMX context stay acquired between runs; only for a program the worker runs alone)
#
# scripts/uopgen/targets/onnx_dsp.rb builds the kernel calls, dsp_graph.rb emits them and builds the FastRPC skel. Needs
# HEXAGON_SDK_ROOT and HEXAGON_TOOLCHAIN (its hexagon-clang compiles the kernels). Only the ops onnx_dsp.rb lists are supported;
# anything else stops the compile with the op's name.
require "json"
require "tmpdir"
require_relative "../../../scripts/uopgen/targets/onnx_dsp"

arch = "v68"
keep = nil
keep_hmx = false
kv16 = false
args = []
it = ARGV.each
loop do
  a = it.next
  case a
  when "--arch" then arch = it.next
  when "--keep" then keep = it.next
  when "--keep-hmx" then keep_hmx = true
  when "--kv16" then kv16 = true
  else args << a
  end
end
abort "usage: compile_nfcxx.rb INPUT.onnx OUTPUT.tghx [MANIFEST.json] [--arch v68] [--keep DIR] [--keep-hmx] [--kv16]" unless [2, 3].include?(args.size)
input, output, manifest = args

work = keep || Dir.mktmpdir("nfcxx-dsp-", ENV.fetch("TMPDIR", "/tmp"))
begin
  FileUtils.mkdir_p(work)
  info = UopGen::OnnxDSP.compile(input, output, work, arch: arch, keep_hmx: keep_hmx, kv16: kv16)
  warn "emitted #{info[:calls]} calls (#{info[:threaded_calls]} threaded), #{info[:kernels]} kernels, hmx=#{info[:hmx]}, " \
       "#{(info[:blob] / 1e6).round(1)} MB weights -> #{output} (#{(File.size(output) / 1e6).round(1)} MB)"
  if manifest
    File.write(manifest, JSON.generate(
      "schema_version" => 1,
      "compiler" => { "name" => "nfcxx-onnx_dsp", "version" => "1", "id" => "nfcxx-hexagon-#{arch}" },
      "target" => { "backend" => "hexagon-fastrpc", "device" => "cdsp", "chip" => arch },
      "artifact" => { "format" => "tghx-#{arch}", "abi" => "tg_graph-idl-1" },
      "io" => { "dtype" => "mixed", "layout" => "onnx", "dynamic_shapes" => false },
      "capabilities" => { "ops" => [], "dtypes" => ["float32"] },
      "legalization" => { "profile" => "none", "version" => 1 },
      "program" => { "calls" => info[:calls], "kernels" => info[:kernels], "threads" => UopGen::OnnxDSP::POOL, "hmx" => info[:hmx],
                     "weights_bytes" => info[:blob], "scratch_bytes" => info[:scratch] }
    ))
  end
rescue UopGen::OnnxDSP::Error, UopGen::OnnxDSPOps::Error, UopGen::OnnxDSPConv::Error, UopGen::OnnxModel::Error => e
  abort "compile_nfcxx: #{e.message}"
ensure
  FileUtils.rm_rf(work) unless keep
end
