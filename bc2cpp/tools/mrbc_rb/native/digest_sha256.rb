# frozen_string_literal: true
# `require 'digest'` of the native mrbc_rb (docs/notes/mrbc-rb-native.md): Digest::SHA256.hexdigest, the one digest
# mrbc_rb uses (Annotations.fingerprint, a def's hash in the annotation side table). FIPS 180-4's SHA-256 over the
# String's bytes, in plain Integer arithmetic (the words are masked to 32 bits), giving the same lower-case hex digits as
# CRuby's Digest::SHA256.hexdigest.
module Digest
  class SHA256
    K = [
      0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
      0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
      0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
      0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
      0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
      0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
      0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
      0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
    ].freeze
    H0 = [0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19].freeze
    MASK = 0xffffffff

    def self.rotr(x, n) = ((x >> n) | (x << (32 - n))) & MASK

    def self.hexdigest(str)
      bytes = str.b.bytes
      bits = bytes.size * 8
      bytes << 0x80
      bytes << 0 until bytes.size % 64 == 56
      7.downto(0) { |i| bytes << ((bits >> (i * 8)) & 0xff) }
      h = H0.dup
      w = Array.new(64, 0)
      pos = 0
      while pos < bytes.size
        i = 0
        while i < 16
          j = pos + i * 4
          w[i] = (bytes[j] << 24) | (bytes[j + 1] << 16) | (bytes[j + 2] << 8) | bytes[j + 3]
          i += 1
        end
        while i < 64
          s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3)
          s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10)
          w[i] = (w[i - 16] + s0 + w[i - 7] + s1) & MASK
          i += 1
        end
        a, b, c, d, e, f, g, hh = h
        i = 0
        while i < 64
          t1 = (hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g & MASK)) + K[i] + w[i]) & MASK
          t2 = ((rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c))) & MASK
          hh = g
          g = f
          f = e
          e = (d + t1) & MASK
          d = c
          c = b
          b = a
          a = (t1 + t2) & MASK
          i += 1
        end
        h = [(h[0] + a) & MASK, (h[1] + b) & MASK, (h[2] + c) & MASK, (h[3] + d) & MASK,
             (h[4] + e) & MASK, (h[5] + f) & MASK, (h[6] + g) & MASK, (h[7] + hh) & MASK]
        pos += 64
      end
      h.map { |x| format('%08x', x) }.join
    end
  end
end
