#!/usr/bin/env ruby
# frozen_string_literal: true

# Replays golden cases recorded from the Python originals in onnx-simplifier/scripts/axera against the Ruby
# port: the MCode codec (mcode.py), the reference-stream patchers (tiny_emit.py), Transpose field fitting
# (transpose_fields.py) and ReduceSum offsets (reducesum_decode.py). Each case holds the call's arguments
# and either the Python result (byte results as SHA-256) or the fact that Python refused the call; the Ruby
# port must return the same result, or raise UopGen::Axera::Error.
#
# golden.json.gz was recorded by running onnx-simplifier's own tests for those modules with every call
# logged, plus generated cases for the codec on one or two fixtures per op family and for the patchers its
# tests never call. Input streams are Pulsar2-compiled fixtures from onnx-simplifier/scripts/axera/fixtures,
# patched or not.
require "digest"
require "json"
require "zlib"
require_relative "../../../scripts/uopgen/targets/axera"

A = UopGen::Axera
DOC = JSON.parse(Zlib::GzipReader.open(File.join(__dir__, "golden.json.gz"), &:read))
BLOBS = DOC["blobs"].transform_values { |h| [h].pack("H*") }

def dec(v)
  case v
  when Array then v.map { |x| dec(x) }
  when Hash
    return BLOBS.fetch(v["blob"]) if v.key?("blob")
    return Float(v["f"]) if v.key?("f")
    return v["set"].map { |x| dec(x) } if v.key?("set")
    return v["dict"].to_h { |k, x| [dec(k), dec(x)] } if v.key?("dict")
    raise "unknown encoding #{v.keys}"
  else v
  end
end

def canon(records)
  rows = records.map do |r|
    r.to_h { |k, x| [k, x.is_a?(String) && x.encoding == Encoding::BINARY ? x.unpack1("H*") : x] }.sort.to_h
  end
  Digest::SHA256.hexdigest(JSON.generate(rows))
end

TINY = {
  "_find_all" => :mcode_find_all, "_strided_run" => :mcode_strided_run,
  "_conv_reg8_slot_bytes" => :conv_reg8_slot_bytes, "_gemm_reg8_group_bounds" => :gemm_reg8_group_bounds
}.freeze

# Python passed some arguments by keyword. Ruby keyword parameters take them as keywords; the rest go to the
# positional slot after the given positional arguments, in the Python call's keyword order (which follows
# the Python signature in every recorded case).
def send_py(name, args, kw)
  params = A.method(name).parameters
  keys = params.select { |t, _| %i[key keyreq].include?(t) }.map(&:last)
  kwargs = kw.select { |k, _| keys.include?(k) }
  A.public_send(name, *args, *kw.reject { |k, _| keys.include?(k) }.values, **kwargs)
end

def call(c)
  args = dec(c["args"])
  kw = dec(c["kwargs"]).transform_keys(&:to_sym)
  case c["module"]
  when "tiny_emit"
    send_py(TINY.fetch(c["fn"], c["fn"].to_sym), args, kw)
  when "transpose_fields"
    send_py({ "fit" => :transpose_fit, "predict" => :transpose_predict, "mismatches" => :transpose_mismatches,
              "score" => :transpose_score }.fetch(c["fn"]), args, kw)
  when "reducesum_decode"
    A.reducesum_main_offsets(*args, **kw)
  when "mcode"
    mc = args[0]
    case c["fn"]
    when "stream_bounds" then A.mcode_stream_bounds(mc)
    when "decode_digest"
      if kw[:full]
        lo, hi = A.mcode_stream_bounds(mc)
        canon(A.mcode_decode(mc, start: lo, stop: hi, **A::MCODE_FULL_RULE))
      else
        canon(A.mcode_decode(mc))
      end
    when "encode_roundtrip"
      lo, hi = A.mcode_stream_bounds(mc)
      A.mcode_encode(A.mcode_decode(mc, start: lo, stop: hi, **A::MCODE_FULL_RULE)) == mc.byteslice(lo, hi - lo)
    when "nonzero_coverage" then A.mcode_nonzero_coverage(mc)
    when "check" then A.mcode_check(mc)
    when "check_count" then A.mcode_check(mc).size
    else raise "unknown mcode case #{c["fn"]}"
    end
  else raise "unknown module #{c["module"]}"
  end
end

def same?(fn, got, want)
  case want
  when Hash
    if want.key?("sha256")
      return got.is_a?(String) && got.bytesize == want["len"] && Digest::SHA256.hexdigest(got) == want["sha256"]
    end
    return got.is_a?(Hash) && got.to_a == dec(want).to_a if want.key?("dict")
    dec(want) == got
  when Array
    if fn == "nonzero_coverage"
      frac, runs = dec(want)
      return (got[0] - frac).abs < 1e-11 && got[1] == runs
    end
    dec(want) == got
  else
    dec(want) == got
  end
end

failures = []
counts = Hash.new(0)
DOC["cases"].each_with_index do |c, i|
  label = "#{i} #{c["module"]}.#{c["fn"]}"
  begin
    got = call(c)
  rescue A::Error => e
    if c.key?("error")
      counts[c["fn"]] += 1
    else
      failures << "#{label}: raised #{e.message}"
    end
    next
  rescue StandardError => e
    failures << "#{label}: #{e.class}: #{e.message} (#{e.backtrace.first})"
    next
  end
  if c.key?("error")
    failures << "#{label}: Python raised #{c["error"]}, Ruby returned #{got.inspect[0, 80]}"
  elsif same?(c["fn"], got, c["result"])
    counts[c["fn"]] += 1
  else
    failures << "#{label}: got #{got.inspect[0, 160]}, want #{c["result"].inspect[0, 160]}"
  end
end

failures.first(25).each { |f| warn "FAIL #{f}" }
abort "#{failures.size} of #{DOC["cases"].size} golden cases failed" unless failures.empty?
puts "OK: #{DOC["cases"].size} golden cases over #{counts.size} functions"
