# frozen_string_literal: true

# AX650 MCode instruction-stream codec (onnx-simplifier scripts/axera/mcode.py: tokenize, decode, encode,
# stream_bounds, nonzero_coverage, check, codec_violations).
#
# `mcode_decode` splits a command-queue stream into records that carry every byte, and `mcode_encode` writes
# them back: `mcode_encode(mcode_decode(m))` reproduces the stream byte for byte, which is what makes an
# in-place edit safe. `mcode_check` lists every structural invariant confirmed on an AX650N that a stream
# breaks. None of this evaluates what a verb computes; see mcode.py's module docstring.
module UopGen
  module Axera
    MCODE_VERBS = [0xA1, 0xA2, 0xA3, 0xA8, 0xA9].freeze
    MCODE_VERBS6 = (MCODE_VERBS + [0xA7]).freeze
    MCODE_ALL_TAGS = (0x81...0xA0).to_a.freeze
    # Every validated form (mcode.py FULL_RULE).
    MCODE_FULL_RULE = {
      tags: MCODE_ALL_TAGS + [0xA1], pmax: 4, bare: true, extra_byte_tags: [0x9F], verbs: MCODE_VERBS6,
      odd_tags: [0xC1, 0xE1], companion: true, quintet: true, lookahead: 64, pair_prefix: true, fixed5: true,
      vprefix: true, octet: true, template8: true, c1five: true, repeat: true, stutter: true, nprefix: true,
      terminal: true, trailer: true
    }.freeze
    # Tags that can open a short unit, including a1 and the odd-register (bit 6) forms.
    MCODE_TAGS = (MCODE_ALL_TAGS + [0xA1]).flat_map { |t| [t, t | 0x40] }.uniq.freeze

    MCODE_RULE_DEFAULTS = {
      tags: nil, pmax: 3, bare: false, extra_byte_tags: [], verbs: nil, odd_tags: [], companion: false,
      quintet: false, lookahead: 0, pair_prefix: false, fixed5: false, vprefix: false, octet: false,
      template8: false, c1five: false, repeat: false, stutter: false, nprefix: false, terminal: false,
      trailer: false
    }.freeze

    # Greedy walk with lookahead adjudication. Returns [offset, kind, a, b, c] tokens (mcode.py tokenize).
    class MCodeTokenizer
      def initialize(mc, start, stop, rule)
        unknown = rule.keys - MCODE_RULE_DEFAULTS.keys
        raise Error, "unknown mcode rule keys #{unknown}" unless unknown.empty?
        r = MCODE_RULE_DEFAULTS.merge(rule)
        @m = mc.b
        @n = @m.bytesize
        @start = start
        @end = stop.nil? ? @n - 252 : stop
        @tags = table(r[:tags] || (0x81..0x84).to_a)
        @extra = table(r[:extra_byte_tags])
        @verbs = table(r[:verbs] || MCODE_VERBS)
        @odd = table(r[:odd_tags])
        @pmax = r[:pmax]
        @r = r
      end

      def table(list)
        t = Array.new(256, false)
        list.each { |v| t[v] = true }
        t
      end

      def at(i) = @m.getbyte(i)

      def verb?(i)
        i + 3 < @n && @verbs[at(i)] && at(i + 1).zero? && (at(i + 2) % 0x10).zero?
      end

      def companion?(i)
        return false if !@r[:companion] || i + 15 > @end
        field = at(i + 1)
        bank = at(i + 2)
        return false if field % 0x10 != 0 || at(i + 7) != 0xA1 || at(i + 8) != 0
        nfield = at(i + 9)
        nbank = at(i + 10)
        return false if nfield % 0x10 != 0
        (bank == nbank && (nfield - field) % 0x100 == 0x10) || (field == 0xF0 && nfield.zero? && nbank == bank + 1)
      end

      def short_len(i)
        return 0 if i >= @n
        p = at(i)
        if p <= @pmax && i + p + 3 < @n && @tags[at(i + p + 2)]
          return p + 4 + (@extra[at(i + p + 2)] ? 1 : 0)
        end
        0
      end

      def quintet?(i)
        @r[:quintet] && i + 4 < @n && at(i) == 0x04 && at(i + 1) == at(i + 3) && at(i + 2) == at(i + 4)
      end

      def octet?(i)
        @r[:octet] && i + 7 < @n && at(i) == 0x04 && at(i + 1) == 0x40 && at(i + 2) == 0x84 &&
          at(i + 3) == 0x18 && at(i + 4) == 0x83 && at(i + 7) == 0x40 &&
          !quintet?(i + 6) && !companion?(i + 6) && !companion?(i + 7)
      end

      def template8?(i)
        @r[:template8] && i + 7 < @n && at(i) == 0x01 && at(i + 1) == 0x98 && at(i + 2) == 0x02 &&
          at(i + 3) == 0x83 && at(i + 5) == 0x83 && at(i + 6) == 0x0E && at(i + 7) == 0x05 &&
          !companion?(i) && !companion?(i + 1)
      end

      def c1five?(i)
        @r[:c1five] && i + 4 < @n && [0x01, 0x30].include?(at(i)) && at(i + 3) == 0xC1 && at(i + 4).even?
      end

      def repeat?(i)
        @r[:repeat] && i + 4 < @n && at(i) == 0x30 && at(i + 1) == 0x03 && at(i + 3) == 0x03 && at(i + 4) == 0x09
      end

      def pair_prefix?(i)
        return false if i + 1 >= @n || !@r[:pair_prefix]
        if at(i) == 0x05 && at(i + 1) == 0x90
          return (i + 2 >= @end || at(i + 2).odd?) && !companion?(i + 1)
        end
        at(i) == 0x0B && at(i + 1) == 0x91 && i + 5 < @n && at(i + 2) == 0xA1 && at(i + 3).zero? &&
          at(i + 4) == 0xB0 && at(i + 5) == 0x03 && !companion?(i + 1)
      end

      def nprefix?(i)
        @r[:nprefix] && i + 11 < @n && @m.byteslice(i, 10) == "\x09\x0C\x80\xFE\x01\x01\xA1\x00\xD0\x0C".b
      end

      def fixed5?(i)
        @r[:fixed5] && i + 4 < @n && at(i) == 0x01 && at(i + 1) == 0xA4 && at(i + 2).zero? && at(i + 3) == 0xC1
      end

      def vprefix?(i)
        @r[:vprefix] && i + 7 < @n && @m.byteslice(i, 8) == "\x05\x10\xE2\x0E\xA1\x00\xC0\x81".b
      end

      def terminal?(i)
        @r[:terminal] && i >= 2 && i + 9 < @n && at(i) == 0x0B && at(i + 1) == 0x01 && at(i - 2) == 0x82 &&
          at(i - 1) == 0x08 && @m.byteslice(i + 2, 8) == ("\x00".b * 8)
      end

      def trailer_single?(i)
        @r[:trailer] && i >= 2 && i + 3 < @n && [0x23, 0x24, 0x26, 0x2B].include?(at(i)) &&
          @m.byteslice(i - 2, 2) == "\x00\x00".b && at(i + 1) == 0xA7 && at(i + 2).zero? && (at(i + 3) % 0x10).zero?
      end

      def plain_step(i)
        return [[i, "W", at(i), at(i + 1), at(i + 2)], i + 7] if companion?(i)
        if verb?(i)
          n = !(verb?(i + 8) || short_len(i + 8).positive?) && (verb?(i + 7) || short_len(i + 7).positive?) ? 7 : 8
          return [[i, "V", at(i), at(i + 2), at(i + 3)], i + n]
        end
        sl = short_len(i)
        return [[i, "S", at(i), at(i + sl - 2), at(i + 1)], i + sl] if sl.positive?
        return [[i, "Q", at(i + 1), at(i + 2), 0], i + 5] if quintet?(i)
        return [[i, at(i) == 0x0B ? "P" : "D", at(i), at(i + 1), 0], i + 2] if pair_prefix?(i)
        return [[i, "L", 0, 0, 0], i + 2] if terminal?(i)
        return [[i, "A", at(i), 0, 0], i + 1] if trailer_single?(i)
        return [[i, "N", 0, 0, 0], i + 6] if nprefix?(i)
        return [[i, "F", at(i + 4), 0, 0], i + 5] if fixed5?(i)
        return [[i, "X", 0, 0, 0], i + 4] if vprefix?(i)
        return [[i, "C", at(i), at(i + 1), [at(i + 2), at(i + 4)]], i + 5] if c1five?(i)
        return [[i, "R", at(i + 2), 0, 0], i + 5] if repeat?(i)
        if @r[:bare] && i + 1 < @end && @tags[at(i)] && at(i + 1).even?
          return [[i, "B", at(i), at(i + 1), 0], i + 2 + (@extra[at(i)] ? 1 : 0)]
        end
        if @r[:bare] && i + 1 < @end && @odd[at(i)] && at(i + 1).odd?
          return [[i, "B", at(i), at(i + 1), 0], i + 2]
        end
        [[i, "?", at(i), 0, 0], i + 1]
      end

      def simulate_cost(i, stop)
        cost = 0
        lim = [stop, @end].min
        while i < lim
          tok, i = plain_step(i)
          cost += 1 if tok[1] == "?" && !at(tok[0]).zero?
        end
        cost
      end

      def run
        out = []
        i = @start
        la = @r[:lookahead]
        while i < @end
          if la.positive? && @r[:octet] && octet?(i)
            cost_take = simulate_cost(i + 8, i + 8 + la)
            cost_skip = (at(i).zero? ? 0 : 1) + simulate_cost(i + 1, i + 1 + la)
            if cost_take < cost_skip
              out << [i, "E", at(i + 5), at(i + 6), 0]
              i += 8
              next
            end
          end
          tok, nxt = plain_step(i)
          if la.positive? && tok[1] == "S" && at(tok[0] + tok[2] + 2) == 0xA1 && at(tok[0] + tok[2] + 3).zero? &&
             verb?(tok[0] + tok[2] + 2)
            cost_take = simulate_cost(nxt, nxt + la)
            cost_skip = (at(i).zero? ? 0 : 1) + simulate_cost(i + 1, i + 1 + la)
            if cost_skip < cost_take
              out << [i, "?", at(i), 0, 0]
              i += 1
              next
            end
          end
          if la.positive? && @r[:template8] && tok[1] == "S" && template8?(i)
            cost_keep = simulate_cost(nxt, nxt + la)
            cost_take = simulate_cost(i + 8, i + 8 + la)
            if cost_take < cost_keep
              out << [i, "T", at(i + 4), 0, 0]
              i += 8
              next
            end
          end
          if @r[:stutter] && tok[1] == "S" && nxt + 1 < @n &&
             at(nxt - 2) == 0x90 && at(nxt - 1) == 0x03 && at(nxt) == 0x90 && at(nxt + 1) == 0x03 &&
             !companion?(nxt) && short_len(nxt + 1).zero? && !companion?(nxt + 1)
            out << tok << [nxt, "Y", 0x90, 0x03, 0]
            i = nxt + 2
            next
          end
          out << tok
          i = nxt
        end
        out
      end
    end

    def self.mcode_tokenize(mc, start: 297, stop: nil, **rule)
      MCodeTokenizer.new(mc, start, stop, rule).run
    end

    # Records with every byte needed to write the stream back (mcode.py decode). Keys are strings, byte
    # fields are binary Strings, and every record carries "at", its offset in the stream.
    def self.mcode_decode(mc, start: nil, stop: nil, **rule)
      mc = mc.b
      lo = start.nil? ? 297 : start
      hi = stop.nil? ? mc.bytesize - 252 : stop
      toks = mcode_tokenize(mc, start: lo, stop: hi, **rule)
      toks.each_with_index.map do |t, i|
        o, kind = t[0], t[1]
        n = (i + 1 < toks.size ? toks[i + 1][0] : hi) - o
        case kind
        when "V" then { "at" => o, "kind" => "V", "verb" => t[2], "field" => t[3], "bank" => t[4], "operand" => mc.byteslice(o + 4, n - 4) || "".b }
        when "W" then { "at" => o, "kind" => "W", "x" => t[2], "field" => t[3], "bank" => t[4], "operand" => mc.byteslice(o + 3, 4) }
        when "S"
          p = t[2]
          { "at" => o, "kind" => "S", "p" => p, "payload" => mc.byteslice(o + 1, p + 1), "tag" => mc.getbyte(o + p + 2),
            "reg" => mc.getbyte(o + p + 3), "extra" => mc.byteslice(o + p + 4, [n - p - 4, 0].max) || "".b }
        when "B" then { "at" => o, "kind" => "B", "tag" => t[2], "reg" => t[3], "extra" => mc.byteslice(o + 2, [n - 2, 0].max) || "".b }
        when "Q", "P", "D", "E", "Y" then { "at" => o, "kind" => kind, "a" => t[2], "b" => t[3] }
        when "N", "X", "L" then { "at" => o, "kind" => kind }
        when "F" then { "at" => o, "kind" => "F", "w" => t[2] }
        when "T" then { "at" => o, "kind" => "T", "r" => t[2] }
        when "C" then { "at" => o, "kind" => "C", "h" => t[2], "a" => t[3], "b" => t[4][0], "d" => t[4][1] }
        when "R" then { "at" => o, "kind" => "R", "x" => t[2] }
        when "A" then { "at" => o, "kind" => "A", "v" => t[2] }
        else { "at" => o, "kind" => "raw", "byte" => t[2] }
        end
      end
    end

    # Writes decoded records back out (mcode.py encode); reads nothing but the records.
    def self.mcode_encode(records)
      out = +"".b
      records.each do |r|
        out << case r["kind"]
               when "V" then [r["verb"], 0, r["field"], r["bank"]].pack("C4") + r["operand"]
               when "W" then [r["x"], r["field"], r["bank"]].pack("C3") + r["operand"]
               when "S" then [r["p"]].pack("C") + r["payload"] + [r["tag"], r["reg"]].pack("C2") + r["extra"]
               when "B" then [r["tag"], r["reg"]].pack("C2") + r["extra"]
               when "Q" then [0x04, r["a"], r["b"], r["a"], r["b"]].pack("C5")
               when "P", "D", "Y" then [r["a"], r["b"]].pack("C2")
               when "N" then "\x09\x0C\x80\xFE\x01\x01".b
               when "F" then [0x01, 0xA4, 0x00, 0xC1, r["w"]].pack("C5")
               when "X" then "\x05\x10\xE2\x0E".b
               when "E" then [0x04, 0x40, 0x84, 0x18, 0x83, r["a"], r["b"], 0x40].pack("C8")
               when "T" then [0x01, 0x98, 0x02, 0x83, r["r"], 0x83, 0x0E, 0x05].pack("C8")
               when "C" then [r["h"], r["a"], r["b"], 0xC1, r["d"]].pack("C5")
               when "R" then [0x30, 0x03, r["x"], 0x03, 0x09].pack("C5")
               when "L" then "\x0B\x01".b
               when "A" then [r["v"]].pack("C")
               else [r["byte"]].pack("C")
               end
      end
      out
    end

    # [first instruction byte, one past the last]: the FlatBuffers header and tail are not instructions.
    def self.mcode_stream_bounds(mc)
      m = mcode_parse_manifest(mc)
      last = m[:segments].last or raise Error, "mcode_stream_bounds: no segments"
      [m[:header_bytes], last[:offset] + last[:length]]
    end

    # Fraction of non-zero stream bytes the rule explains, and the unexplained non-zero runs [start, end).
    def self.mcode_nonzero_coverage(mc, **overrides)
      mc = mc.b
      lo, hi = mcode_stream_bounds(mc)
      toks = mcode_tokenize(mc, start: lo, stop: hi, **MCODE_FULL_RULE.merge(overrides))
      nonzero = (lo...hi).count { |i| !mc.getbyte(i).zero? }
      runs = []
      last = nil
      toks.each do |o, kind|
        next unless kind == "?" && !mc.getbyte(o).zero?
        if last == o
          runs[-1][1] = o + 1
        else
          runs << [o, o + 1]
        end
        last = o + 1
      end
      unexplained = runs.sum { |a, b| b - a }
      [(nonzero - unexplained).fdiv(nonzero), runs]
    end

    def self.mcode_py_runs(runs) = "[#{runs.map { |a, b| "(#{a}, #{b})" }.join(", ")}]"

    # Every structural invariant confirmed on an AX650N that the blob breaks (mcode.py check). Messages
    # follow mcode.py's wording; an empty list means the blob is well-formed as far as the format is known.
    def self.mcode_check(blob, strict: true)
      mc = blob.b
      bad = []
      begin
        m = mcode_parse_manifest(mc)
      rescue Error => e
        return ["tail: no readable segment table (#{e.message})"]
      end
      segs = m[:segments]
      header = m[:header_bytes]
      vec = m[:tail_vector]
      stop = segs.last[:offset] + segs.last[:length]
      bad << "segments: tile to #{stop}, tail vector is at #{vec}" if stop != vec - m[:tail_padding]
      segs.each do |s|
        bad << "segment at #{s[:offset]}: length #{s[:length]} is not a whole word" unless (s[:length] % 8).zero?
        if s[:offset] < header || s[:offset] + s[:length] > mc.bytesize
          bad << "segment at #{s[:offset]}: length #{s[:length]} leaves the blob"
        end
      end
      return bad + ["segments: span #{header}..#{stop} is not inside the blob"] unless header < stop && stop <= mc.bytesize

      records = mcode_decode(mc, start: header, stop: stop, **MCODE_FULL_RULE)
      bad << "codec: re-encoding the decoded records is not byte-exact" if mcode_encode(records) != mc.byteslice(header, stop - header)
      starts = records.select { |r| r["kind"] == "V" && r["verb"] == 0xA7 }.map { |r| r["at"] }.to_h { |a| [a, true] }
      segs.drop(1).each do |s|
        bad << "segment at #{s[:offset]}: no a7 within four bytes of the boundary" unless (-4..4).any? { |d| starts[s[:offset] + d] }
      end
      records.each do |r|
        bad << format("at %d: unknown verb %#04x", r["at"], r["verb"]) if r["kind"] == "V" && !MCODE_VERBS6.include?(r["verb"])
        bad << format("at %d: unknown tag %#04x", r["at"], r["tag"]) if %w[S B].include?(r["kind"]) && !MCODE_TAGS.include?(r["tag"])
      end
      covered, runs = mcode_nonzero_coverage(mc)
      bad << format("coverage: only %.1f%% of non-zero bytes explained %s", covered * 100, mcode_py_runs(runs.first(4))) if strict && covered < 0.94
      long_runs = runs.select { |a, b| b - a > 12 }
      bad << "stream: unexplained runs longer than eight bytes #{mcode_py_runs(long_runs.first(4))}" if strict && !long_runs.empty?
      bad + mcode_codec_violations(mc)
    end

    # LZ77 framing of every compressed segment (mcode.py codec_violations).
    def self.mcode_codec_violations(blob)
      mc = blob.b
      begin
        m = mcode_parse_manifest(mc)
      rescue Error => e
        return ["tail: no readable segment table (#{e.message})"]
      end
      bad = []
      m[:segments].each do |s|
        next unless s[:compressed]
        pos, length, size = s[:offset], s[:length], s[:compressed_len]
        where = "segment at #{pos}"
        if size > length
          bad << "#{where}: key 5 stream of #{size} bytes overruns its #{length}-byte slot"
          next
        end
        padded = (size + 31) / 32 * 32
        bad << "#{where}: slot is #{length} bytes, key 5 = #{size} pads to #{padded}" if length != padded
        pad = mc.byteslice(pos + size, length - size) || "".b
        bad << "#{where}: padding after the #{size}-byte stream is not zero" if pad.each_byte.any? { |b| !b.zero? }
        stream = mc.byteslice(pos, size)
        unless !stream.empty? && stream.getbyte(0) < 0x80 && stream.byteslice(1, 3) == "\xA7\x00\x00".b
          bad << "#{where}: stream does not open with the a7 00 00 header"
        end
        begin
          raw = short_unit_decode(stream)
        rescue Error => e
          bad << "#{where}: does not decompress (#{e.message})"
          next
        end
        bad << "#{where}: decompresses to #{raw.bytesize} bytes, not whole 8-byte records" unless (raw.bytesize % 8).zero?
        odd = (0..(raw.bytesize - 8)).step(8).select do |w|
          rec = raw.byteslice(w, 8)
          rec.each_byte.any? { |b| !b.zero? } && !(rec.getbyte(0) >= 0xA0 && rec.getbyte(1).zero?)
        end.map { |w| w / 8 }
        unless odd.empty?
          bad << "#{where}: #{odd.size} decompressed word(s) are not records (first at record #{odd[0]}); " \
                 "a patch likely overwrote an LZ77 token"
        end
      end
      bad
    end
  end
end
