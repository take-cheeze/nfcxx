#!/usr/bin/env ruby
# frozen_string_literal: true
# scripts/uopgen/targets/dsp_graph.rb against the tinygrad fork: three captures (fixtures/, made by mk_fixture.py with the fork)
# replayed through the call reordering and the emitter must give the fork's call order and, byte for byte, its graph.h, k<n>.c
# and blob.bin (sha256 in fixtures/cases.json). Then the artifact container, the input blob and the vgather rewrite.
require "digest"
require "json"
require "tmpdir"
require "zlib"
require_relative "../../../scripts/uopgen/targets/dsp_graph"

DG = UopGen::DSPGraph
FIX = File.join(__dir__, "fixtures")
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

def gunzip(path) = Zlib::GzipReader.open(path) { |g| g.read.b }

# 1. the fork's three cases: a tiny PLaMo 3 Q8B program (HMX int4 GEMMs, state, the VTCM arena; again with a 64 KB arena and
#    HMX overlap on) and an attention graph whose threaded kernels run on the pool, one of them beside an HMX call
cases = JSON.parse(File.read(File.join(FIX, "cases.json")))
models = {}
cases.each do |name, c|
  json, regions = models[c["model"]] ||= [gunzip(File.join(FIX, "#{c["model"]}.capture.json.gz")).force_encoding("UTF-8"),
                                          gunzip(File.join(FIX, "#{c["model"]}.regions.bin.gz"))]
  cap = DG.load_capture(json, regions)
  env = c["env"]
  idx = cap.calls.each_with_index.to_h { |x, i| [x.object_id, i] }
  check(DG.schedule(cap.calls, env).map { |x| idx[x.object_id] } == c["order"], "#{name}: the call order after reordering")
  Dir.mktmpdir do |out|
    info = DG.emit_capture(out, cap, env)
    got = Dir.children(out).sort
    check(got == c["sha256"].keys.sort, "#{name}: the emitted files (#{got.size} vs #{c["sha256"].size})")
    c["sha256"].each do |f, sha|
      check(Digest::SHA256.file(File.join(out, f)).hexdigest == sha, "#{name}: #{f} differs from the fork's")
    end
    check(info[:kernels] == got.count { |f| f.start_with?("k") }, "#{name}: info kernels")
    gh = File.read(File.join(out, "graph.h"))
    case name
    when "default"
      check(gh.include?("#define G_NSTATE 4") && gh.include?("#define G_HMX 1") && info[:vtcm_regions].positive?, "default: state, HMX, VTCM")
    when "overlap_vtcm64"
      check(info[:vtcm_bytes] <= 64 * 1024, "overlap_vtcm64: the VTCM arena fits 64 KB")
    when "threads"
      check(info[:threaded_calls].positive? && info[:hmx_overlap] == 1 && gh.include?("G_PARALLEL_HMX(g_t"), "threads: pool and overlap")
    end
    # the qemu harness and the build files come with the program
    DG.write_skel_files(out)
    check(File.read(File.join(out, "skel.c")).include?("tg_graph_run") && File.read(File.join(out, "tg_graph.idl")).include?("interface"),
          "skel.c and tg_graph.idl")
  end
end

# 2. the artifact container: magic, count, then (u32 name length, name, u64 size, bytes) per file; the program lines as written
files = [["tg_graph.so", "\x7fELF\x01".b], ["blob.bin", ("\x00\x01" * 70).b], ["program.txt", cases["threads"]["program"]]]
art = DG.pack_container(files, "v68")
check(art.byteslice(0, 9) == "TGHXV68\0\x03".b && art.byteslice(9, 3) == "\0\0\0".b, "container header")
check(art.byteslice(12, 4).unpack1("V") == 11 && art.byteslice(16, 11) == "tg_graph.so" && art.byteslice(27, 8).unpack1("Q<") == 5,
      "first file record")
magic, back = DG.unpack_container(art)
check(magic == "TGHXV68\0" && back == files.to_h { |n, d| [n, d.b] }, "container round trip")
check(DG.pack_container([], "v65") == "TGHXV65\0\0\0\0\0".b, "the v65 magic")
check(DG.input_blob(["abc", "x" * 128]) == "abc" + "\0" * 125 + "x" * 128, "inputs padded to 128 bytes")
check(DG.qemu_main_c.include?("static int read(int fd, void* buf, int len) { return syscall") && DG.qemu_main_c.include?("g_call(i, R)"),
      "qemu harness")
check(DG.kernel_flags("v68").include?("-Werror=frame-larger-than") && DG.kernel_flags("v68").include?("-mcpu=hexagonv68"), "kernel flags")

# 3. the vgather rewrite (DSP_V65_VGATHER) of a u16 table lookup, threaded and not, against the fork's (sha256 of its output)
def vg_src(threads)
  core = threads ? ", const int data3_" : ""
  alu = threads ? "((data3_<<8)+(Lidx1<<7))" : "(Lidx1<<7)"
  n, loops = threads ? [1024, 2] : [256, 2]
  lanes = (0...128).map { |l| "(*((data2_65536+(((unsigned short*)(data1_#{n}+alu0))[#{l}]))))" }.join(",")
  "__attribute__((noinline)) void E_t(unsigned short* restrict data0_#{n}, unsigned short* restrict data1_#{n}, " \
    "unsigned short* restrict data2_65536#{core}) {\n" \
    "  for (int Lidx1 = 0; Lidx1 < #{loops}; Lidx1++) {\n    int alu0 = #{alu};\n" \
    "    *((unsigned_short128*)((data0_#{n}+alu0))) = (unsigned_short128){#{lanes}};\n  }\n}\n"
end
{ [true, 4] => "2a028a60d48e7fcf27ce87dcba24627edc2d446cc19774db511ad0115b958f1f",
  [false, 0] => "9adb6eab0c98d810cc568a923fc06d0b1c329b783aa4aa15abca9c765beb7d62" }.each do |(threads, nt), sha|
  out = DG.vgather_kernel("kK", vg_src(threads).sub(/\bvoid\s+E_t\(/, "void kK("), nt)
  check(out && Digest::SHA256.hexdigest(out) == sha, "vgather rewrite (#{nt} threads) matches the fork's")
end
check(DG.vgather_kernel("kK", vg_src(true).sub(/\bvoid\s+E_t\(/, "void kK("), 0).nil?, "no rewrite when the thread count disagrees")
check(DG.vgather_kernel("kK", "void kK(float* restrict data0_4) {}", 0).nil?, "no rewrite for another kernel")

# 4. the source scans
src = "__attribute__((noinline)) void E_x(float* restrict __attribute__((align_value(128))) data0_256, float* restrict data1_256, " \
      "const int data2_) { *((float32*)((data0_256+0))) = *((float32*)((data1_256+0))); data1_256[3] = 0; }\n" \
      "/* vtcm-params: 0 */ /* hmx-tile: 1,2 */ /* vtcm-resident: 0=3,1=-1 */"
check(DG.vtcm_access_ok?(src, 0) && !DG.vtcm_access_ok?(src, 1), "whole-vector access vs a scalar store")
check(DG.listed(src, "hmx-tile") == Set[1, 2] && DG.resident(src) == { 0 => 3, 1 => -1 }, "listed and resident comments")
check(DG.core_param(src, 2) == 2, "the core id parameter")

puts "test_dsp_graph: #{$checks} checks passed"
