#!/usr/bin/env ruby
# frozen_string_literal: true
# scripts/uopgen/targets/hmx_q4.rb: the int4 HMX GEMM's packer and quantizer against the tinygrad fork (digests of its numpy
# pack_int4_hmx), against the packing loop compiled with the host cc, and the kernel header compiled for Hexagon.
require "digest"
require "open3"
require "tmpdir"
require_relative "../../../scripts/uopgen/targets/hmx_q4"

Q4 = UopGen::HMXQ4
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

def check_raises(msg)
  $checks += 1
  yield
  abort "FAIL: expected UopGen::HMXQ4::Error (#{msg})"
rescue Q4::Error
  nil
end

def lcg(seed)
  s = seed
  -> { s = (s * 1_103_515_245 + 12_345) % 2**31 }
end

# 1. fp16 rounding: every finite fp16 value converts back to its own bits, ties go to even, and the edges
(0...0x10000).each do |b|
  next if (b >> 10) & 31 == 31 # infinities and NaNs
  next if Q4.f16_bits(Q4.f16_value(b)) == b
  abort "FAIL: f16 round trip of 0x#{b.to_s(16)}"
end
$checks += 1
check(Q4.f16_bits(1.0 + 2.0**-11) == 0x3c00, "tie to even (down)")
check(Q4.f16_bits(1.0 + 3 * 2.0**-11) == 0x3c02, "tie to even (up)")
check(Q4.f16_bits(2.0**-25) == 0, "half the smallest subnormal rounds to zero")
check(Q4.f16_bits(3 * 2.0**-26) == 1, "above half rounds up to the smallest subnormal")
check(Q4.f16_bits(65_504.0) == 0x7bff && Q4.f16_bits(65_520.0) == 0x7c00, "max and overflow")
check(Q4.f16_bits(-0.0) == 0x8000 && Q4.f16_bits(-2.0) == 0xc000, "signs")

# 2. the packer against the fork's numpy pack_int4_hmx (sha256 of its codes and of its sc as little-endian halfwords)
r = lcg(12_345)
k, n = 256, 64
q = Array.new(k * n) { r.call % 16 - 8 }
s = Array.new((k / 128) * n) { 0x2000 + r.call % 0x1800 }
codes, sc = Q4.pack_int4_hmx(q, s, k, n)
check(codes.size == (n / 32) * (k / 32) * 512 && sc.size == (n / 32) * (k / 128) * 64, "packed sizes")
check(Digest::SHA256.hexdigest(codes.pack("C*")) == "efe76d857da6fc466e2715b4ae1714bd5f58f1e3d083a4073d94de60d67f1843",
      "codes match the fork's pack_int4_hmx")
check(Digest::SHA256.hexdigest(sc.pack("v*")) == "36869a773dfce98f04b0fe9731a9d71297619a01febd7bbf3b1b269a7e28d8cc",
      "sc matches the fork's pack_int4_hmx")
# one code by hand: (row 1, column 0) of tile (0, 0) is HMX halfword tile_idx(1, 0); find its byte by the documented formula
hl = Q4.tile_idx(1, 0)
j = (0...512).find { |jj| m, b = jj / 128, jj % 128; 128 * m + (b.even? ? b / 2 : 64 + b / 2) == hl }
check(codes[j] & 15 == q[1 * n + 0] + 8, "code of (1, 0) at its documented byte")
check(sc[0] == s[0] && sc[1] == s[0] && sc[2] == s[1] && sc[64] == s[n], "scale lanes: two per column, then the next group")

# 3. the ONNX nibbles decode to the codes, and the quantizer is absmax / 7 with ties to even
packed = (0...(k / 2) * n).map { |i| (q[(2 * (i / n)) * n + i % n] + 8) | ((q[(2 * (i / n) + 1) * n + i % n] + 8) << 4) }
check(Q4.unpack_qconst4(packed, k / 2, n) == q, "unpack_qconst4 inverts _qconst4_grouped's packing")
w = Array.new(128 * 32) { |i| i % 32 == 3 ? 0.0 : ((r.call % 2001) - 1000) / 7000.0 }
qq, ss = Q4.quant_g128(w, 128, 32)
check(ss[3] == Q4.f32(1.0 / 7.0) && (0...128).all? { |i| qq[i * 32 + 3].zero? }, "an all-zero column: absmax 1, zero codes")
amax = (0...128).map { |i| Q4.f32(w[i * 32]).abs }.max
check(ss[0] == Q4.f32(amax / 7.0) && qq.minmax.all? { |v| v.between?(-8, 7) }, "absmax / 7 in fp32, codes clipped")
check(Q4.quant_g128([0.5] + [0.0] * 127, 128, 1)[0][0] == 7, "the absmax value maps to 7")
check(Q4.quant_g128([7.0, 2.5] + [0.0] * 126, 128, 1)[0][1] == 2, "2.5 rounds to even")

# 4. errors
check_raises("K not a multiple of 128") { Q4.pack_int4_hmx([0] * (64 * 32), [0] * 32, 64, 32) }
check_raises("N not a multiple of 32") { Q4.pack_int4_hmx([0] * (128 * 16), [0] * 16, 128, 16) }
check_raises("K over the kernel's 10240") { Q4.pack_int4_hmx([0] * (10_368 * 32), [0] * (81 * 32), 10_368, 32) }
check_raises("code out of range") { Q4.pack_int4_hmx([8] + [0] * (128 * 32 - 1), [0] * 32, 128, 32) }
check_raises("scale count") { Q4.pack_int4_hmx([0] * (128 * 32), [0] * 31, 128, 32) }

def cc_run(cc, src, dir, name)
  File.write(File.join(dir, "#{name}.c"), src)
  bin = File.join(dir, name)
  out, st = Open3.capture2e(cc, "-O1", "-o", bin, File.join(dir, "#{name}.c"))
  abort "FAIL: #{name} did not compile:\n#{out}" unless st.success?
  out, st = Open3.capture2e(bin)
  abort "FAIL: #{name} exited #{st.exitstatus}:\n#{out}" unless st.success?
  out
end

Dir.mktmpdir do |dir|
  # 5. the Ruby packer against the same layout compiled with the host cc, on a second shape
  cc = ENV["CC"] || %w[cc gcc clang].find { |c| system("command -v #{c} >/dev/null 2>&1") }
  if cc
    k2, n2 = 384, 96
    q2 = Array.new(k2 * n2) { r.call % 16 - 8 }
    s2 = Array.new((k2 / 128) * n2) { r.call % 0x7c00 }
    c2, sc2 = Q4.pack_int4_hmx(q2, s2, k2, n2)
    out = cc_run(cc, <<~C, dir, "pack")
      #include <stdio.h>
      #{Q4.emit_pack_c}
      static const int8_t q[] = { #{q2.join(",")} };
      static const uint16_t s[] = { #{s2.join(",")} };
      static uint8_t codes[#{c2.size}];
      static uint16_t sc[#{sc2.size}];
      int main(void) {
        hmx_q4_pack(q, s, #{k2}, #{n2}, codes, sc);
        for (size_t i = 0; i < sizeof codes; i++) printf("%u\\n", codes[i]);
        for (size_t i = 0; i < sizeof sc / 2; i++) printf("%u\\n", sc[i]);
        return 0;
      }
    C
    check(out.split.map(&:to_i) == c2 + sc2, "Ruby packer == compiled C packer (#{k2} x #{n2})")
  else
    warn "skip: no host C compiler"
  end

  # 6. the kernel header compiles for Hexagon: with the open clang, the HMX_REF form (no HMX instructions in its assembler),
  #    and with the SDK's hexagon-clang ($HEXAGON_TOOLCHAIN/bin) the real one, threaded (G_SKEL_POOL) and not
  check(Q4.emit_hmx_q4_h.include?("static inline void __hmx_q4_gemm(") || Q4.emit_hmx_q4_h.include?("__hmx_q4_gemm("),
        "header defines __hmx_q4_gemm")
  File.write(File.join(dir, "hmx_q4.h"), Q4.emit_hmx_q4_h)
  inc = File.join(dir, "inc")
  Dir.mkdir(inc)
  File.write(File.join(inc, "string.h"), "#pragma once\n#include <stddef.h>\nvoid* memcpy(void*, const void*, size_t);\n" \
                                         "void* memset(void*, int, size_t);\n")
  use = File.join(dir, "use.c")
  File.write(use, "#include \"hmx_q4.h\"\nunsigned char* __hmx_vtcm;\n" \
                  "void f(__fp16* c, const __fp16* a, const unsigned char* q, const __fp16* s) { __hmx_q4_gemm(c, a, q, s, 8, 2560, 4096); }\n")
  arch = %w[-mv68 -mhvx -mhvx-length=128b -O2 -c]
  clang = ENV["CLANG"] || %w[clang-19 clang-18 clang].find { |c| system("command -v #{c} >/dev/null 2>&1") }
  if clang && system(clang, "--target=hexagon-unknown-linux-musl", "-x", "c", "-c", "-o", File::NULL, "/dev/null", err: File::NULL)
    out, st = Open3.capture2e(clang, "--target=hexagon-unknown-linux-musl", *arch, "-ffreestanding", "-isystem", inc, "-DHMX_REF",
                              use, "-o", File.join(dir, "ref.o"))
    check(st.success?, "hmx_q4.h (HMX_REF) compiles with #{clang}:\n#{out}")
  else
    warn "skip: no clang with the Hexagon target"
  end
  hc = ENV["HEXAGON_TOOLCHAIN"] && File.join(ENV["HEXAGON_TOOLCHAIN"], "bin", "hexagon-clang")
  if hc && File.executable?(hc)
    [[], ["-DG_SKEL_POOL"]].each do |extra|
      out, st = Open3.capture2e(hc, *arch, "-mhmx", *extra, use, "-o", File.join(dir, "hmx.o"))
      check(st.success?, "hmx_q4.h #{extra.join} compiles with hexagon-clang:\n#{out}")
      dis, = Open3.capture2e(File.join(ENV["HEXAGON_TOOLCHAIN"], "bin", "hexagon-llvm-objdump"), "-d", File.join(dir, "hmx.o"))
      check(dis.include?("mxmem"), "the HMX build holds HMX loads (#{extra.join})")
    end
  else
    warn "skip: HEXAGON_TOOLCHAIN not set (the full HMX build)"
  end
end

puts "test_hmx_q4: #{$checks} checks passed"
