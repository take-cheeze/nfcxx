#!/usr/bin/env ruby
# frozen_string_literal: false
# An auditor for uopgen (docs/notes/uop-validate.md), after PolCert's (arXiv 2612.08368, RQ3): random UOp graphs, each rendered with
# random option sets, each program checked by the validator (validate.rb) and, with --exec, run against the scalar program on random
# inputs (differential execution: the operations too, bit for bit).
#
# The graphs aim at the corner cases polyhedral optimizers get wrong: sizes that are not a multiple of the tile or of the 32 lanes,
# or smaller than them; reversed and shifted reads (FLIP, SHRINK, PAD: A[i] = A[N - 1 - i] and friends); transposed operands;
# intermediates read by several kernels (the arena reuses their bytes when they die); an output that is an input, or that appears
# twice; int8 matmuls (vrmpy); reductions over either axis.
#
#   ruby scripts/uopgen/fuzz.rb [--seeds=N] [--start=S] [--exec] [--keep=DIR] [-v]
#
# A failure prints the seed, the options and the validator's reasons; --keep writes the graph (graph-<seed>.json) for uopgen.rb.
require "json"
require "optparse"
require "open3"
require "tmpdir"
require "stringio"
require_relative "validate"

module UopGen
  module Fuzz
    OPTION_SETS = [
      {}, { tile: 2 }, { tile: 3 }, { tile: 4 }, { prefetch: true }, { dma: true }, { dma: true, tile: 2, prefetch: true },
      { udma: true, tile: 3 }, { vtcm: 0 }, { dma: true, vtcm: 0, tile: 2 }, { auto: true }, { auto: true, vtcm: 0, tile: 2 },
      { vtcm: 0, vtcm_chunk: 128 }, { vtcm: 0, vtcm_chunk: 256, tile: 2, dma: true }, { vector: false }
    ].freeze

    # A graph under construction: nodes as graph_json writes them.
    class G
      attr_reader :nodes, :roots, :inputs

      def initialize(rng)
        @rng = rng
        @nodes = []
        @roots = []
        @inputs = []
        @shape = {}
      end

      def node(op, dtype, shape, arg: [], src: [], name: nil, value: nil)
        h = { op: op, dtype: dtype, shape: shape, arg: arg, src: src }
        h[:name] = name if name
        h[:value] = value.to_s unless value.nil?
        @nodes << h
        @nodes.size - 1
      end

      def shape(n) = @nodes[n][:shape]
      def dtype(n) = @nodes[n][:dtype]

      def var(shape, dtype = "int32")
        name = "x#{@inputs.size}"
        @inputs << name
        node("VAR", dtype, shape, name: name)
      end

      def const(v, shape, dtype = "int32")
        c = node("CONST", dtype, shape.map { 1 }, value: v)
        shape.all?(1) ? c : node("EXPAND", dtype, shape, arg: shape, src: [c])
      end

      def alu(op, a, b) = node(op, op == "CMPLT" || op == "CMPNE" ? "bool" : dtype(a), shape(a), src: [a, b])
      def reshape(a, s) = node("RESHAPE", dtype(a), s, arg: s, src: [a])
      def expand(a, s) = node("EXPAND", dtype(a), s, arg: s, src: [a])
      def permute(a, p) = node("PERMUTE", dtype(a), p.map { |k| shape(a)[k] }, arg: p, src: [a])
      def flip(a, axes) = node("FLIP", dtype(a), shape(a), arg: axes, src: [a])
      def cast(a, dt) = node("CAST", dt, shape(a), src: [a])

      def shrink(a, starts, ends)
        node("SHRINK", dtype(a), starts.zip(ends).map { |s, e| e - s }, arg: starts + ends, src: [a])
      end

      def pad(a, before, after)
        node("PAD", dtype(a), shape(a).each_with_index.map { |d, k| d + before[k] + after[k] }, arg: before + after, src: [a])
      end

      def reduce(op, a, axis)
        s = shape(a).dup
        s[axis] = 1
        node(op, dtype(a), s, arg: [axis], src: [a])
      end

      # a [m, k] @ b [k, n], through [m, k, n] and a reduction over k
      def matmul(a, b)
        m, k = shape(a)
        n = shape(b)[1]
        x = expand(reshape(a, [m, k, 1]), [m, k, n])
        y = expand(reshape(b, [1, k, n]), [m, k, n])
        reshape(reduce("REDUCE_SUM", alu("MUL", x, y), 1), [m, n])
      end

      def to_json(*) = JSON.generate({ version: 1, nodes: @nodes, roots: @roots, inputs: @inputs })
    end

    def self.pick(rng, a) = a[rng.rand(a.size)]

    def self.dim(rng, lanes: false)
      lanes ? pick(rng, [1, 5, 31, 32, 33, 40, 64, 70, 96]) : pick(rng, [1, 2, 3, 4, 5, 7, 8, 9])
    end

    # an elementwise term on [r, c]: an input read plainly, reversed, shifted, padded or transposed
    def self.term(g, rng, r, c)
      case rng.rand(7)
      when 0 then g.var([r, c])
      when 1 then g.flip(g.var([r, c]), pick(rng, [[0], [1], [0, 1]]))
      when 2
        x = g.var([r + 2, c + 3])
        g.shrink(x, [1, 2], [r + 1, c + 2])
      when 3
        return g.var([r, c]) if c < 3
        g.pad(g.var([r, c - 2]), [0, 1], [0, 1])
      when 4 then g.permute(g.var([c, r]), [1, 0])
      when 5 then g.expand(g.var([r, 1]), [r, c])
      else g.const(pick(rng, [0, 1, -3, 7]), [r, c])
      end
    end

    def self.elementwise(g, rng, a, b)
      case rng.rand(5)
      when 0 then g.alu("ADD", a, b)
      when 1 then g.alu("SUB", a, b)
      when 2 then g.alu("MUL", a, b)
      when 3 then g.alu("MAX", a, b)
      else g.node("WHERE", "int32", g.shape(a), src: [g.alu("CMPLT", a, b), a, b])
      end
    end

    def self.graph(seed)
      rng = Random.new(seed)
      g = G.new(rng)
      case rng.rand(5)
      when 0, 1   # a matmul, maybe transposed, with a bias and the result reused
        m = dim(rng)
        k = dim(rng)
        n = dim(rng, lanes: true)
        a = g.var([m, k])
        b = rng.rand(3).zero? ? g.permute(g.var([n, k]), [1, 0]) : g.var([k, n])
        c = g.matmul(a, b)
        c = elementwise(g, rng, c, term(g, rng, m, n)) if rng.rand(2).zero?
        g.roots << c
        if rng.rand(2).zero?   # c read by a second kernel too: an intermediate with two readers
          d = g.reduce(pick(rng, %w[REDUCE_SUM REDUCE_MAX]), elementwise(g, rng, c, term(g, rng, m, n)), rng.rand(2))
          g.roots << d
        end
      when 2   # an int8 matmul (vrmpy when k is a multiple of 4 and n >= 32)
        m = dim(rng)
        k = pick(rng, [4, 8, 12, 16, 6])
        n = dim(rng, lanes: true)
        a = g.cast(g.var([m, k], "int8"), "int32")
        b = g.cast(g.var([k, n], "int8"), "int32")
        g.roots << g.matmul(a, b)
      when 3   # a chain of elementwise kernels: each intermediate read twice, so it is stored
        r = dim(rng)
        c = dim(rng, lanes: true)
        x = elementwise(g, rng, term(g, rng, r, c), term(g, rng, r, c))
        y = elementwise(g, rng, x, g.flip(x, [1]))
        z = elementwise(g, rng, y, g.shrink(g.pad(y, [0, 1], [0, 0]), [0, 0], [r, c]))
        g.roots << z
        g.roots << z if rng.rand(3).zero?   # an output twice: the copy
      else     # reductions over either axis, and an output that is an input
        r = dim(rng)
        c = dim(rng, lanes: true)
        x = elementwise(g, rng, term(g, rng, r, c), term(g, rng, r, c))
        g.roots << g.reduce(pick(rng, %w[REDUCE_SUM REDUCE_MAX]), x, rng.rand(2))
        g.roots << g.reduce("REDUCE_SUM", x, 0) if rng.rand(2).zero?
        g.roots << g.var([r, 2]) if rng.rand(3).zero?
      end
      g
    end

    # ---- differential execution: the program against the scalar one, on random inputs, compiled by the host's C compiler ----

    def self.harness(graph, seed)
      lines = +"#include <stdint.h>\n#include <stdio.h>\n#include <string.h>\nint nfcuop_run(const void* const* in, void* const* out);\n"
      lines << "int main(void) {\n  uint32_t s = #{seed * 2_654_435_761 % 2**32}u;\n"
      vars = graph.nodes.select { |u| u.op == "VAR" }.to_h { |u| [u.name, u] }
      graph.inputs.each_with_index do |name, k|
        u = vars.fetch(name)
        bytes = UopGen.numel(u.shape) * UopGen::BYTES[u.dtype]
        lines << "  static uint8_t i#{k}[#{bytes}] __attribute__((aligned(128)));\n"
        lines << "  for (int b = 0; b < #{bytes}; b++) { s = s * 1103515245u + 12345u; i#{k}[b] = (uint8_t)(s >> 16); }\n"
      end
      graph.roots.each_with_index do |u, k|
        lines << "  static uint8_t o#{k}[#{UopGen.numel(u.shape) * UopGen::BYTES[u.dtype]}] __attribute__((aligned(128)));\n"
      end
      lines << "  const void* in[] = {#{graph.inputs.each_index.map { |k| "i#{k}" }.join(", ")}#{graph.inputs.empty? ? "0" : ""}};\n"
      lines << "  void* out[] = {#{graph.roots.each_index.map { |k| "o#{k}" }.join(", ")}};\n"
      lines << "  if (nfcuop_run(in, out)) return 2;\n"
      graph.roots.each_with_index do |u, k|
        lines << "  for (unsigned b = 0; b < sizeof o#{k}; b++) printf(\"%02x\", o#{k}[b]);\n  printf(\"\\n\");\n"
      end
      lines << "  return 0;\n}\n"
    end

    def self.execute(dir, name, source, harness)
      File.write(File.join(dir, "#{name}.c"), source)
      File.write(File.join(dir, "main.c"), harness)
      exe = File.join(dir, name)
      vtcm = source.include?("NFC_VTCM_NEED") ? ["-DNFC_VTCM_TEST"] : []
      udma = source.include?("dmstart(%0)") ? ["-DNFC_UDMA_MODEL"] : []
      _, err, st = Open3.capture3(ENV.fetch("CC", "cc"), "-O1", "-w", *vtcm, *udma, "-o", exe, File.join(dir, "#{name}.c"), File.join(dir, "main.c"), "-lm")
      return [nil, "compile: #{err.lines.first(3).join}"] unless st.success?
      out, err, st = Open3.capture3(exe)
      st.success? ? [out, nil] : [nil, "run: exit #{st.exitstatus} #{err}"]
    end

    def self.run(seeds:, start:, exec:, keep:, verbose:)
      fails = 0
      checked = 0
      reads = 0
      Dir.mktmpdir("uopfuzz") do |dir|
        seeds.times do |t|
          seed = start + t
          g = graph(seed)
          graph = Graph.load(StringIO.new(g.to_json))
          ref_out = nil
          OPTION_SETS.each do |opts|
            begin
              src = Validate.render(graph, "hexagon", opts)
            rescue RenderError => e
              warn "seed #{seed} #{opts}: refused: #{e.message}" if verbose
              next
            end
            rep = Validate.check(graph, target: "hexagon", opts: opts, source: src)
            checked += 1
            reads += rep.stats[:reads]
            errs = rep.errors.dup
            if exec && errs.empty?
              ref_out ||= execute(dir, "ref", Validate.reference(graph, "hexagon"), harness(graph, seed))[0]
              got, why = execute(dir, "prog", src, harness(graph, seed))
              errs << (why || "outputs differ from the scalar program's") unless got && got == ref_out
            end
            next if errs.empty?
            fails += 1
            puts "FAIL seed #{seed} #{opts}:"
            errs.first(6).each { |e| puts "  #{e}" }
            File.write(File.join(keep, "graph-#{seed}.json"), g.to_json) if keep
          rescue Validate::Unsupported => e
            fails += 1
            puts "FAIL seed #{seed} #{opts}: the validator cannot read the program: #{e.message}"
          end
          puts "seed #{seed}: #{g.nodes.size} nodes" if verbose
        end
      end
      puts "uopfuzz: #{seeds} graph(s), #{checked} program(s) checked#{exec ? " and run" : ""}, #{reads} element reads, #{fails} failure(s)"
      fails
    end
  end
end

if $PROGRAM_NAME == __FILE__
  o = { seeds: 50, start: 1, exec: false, keep: nil, verbose: false }
  OptionParser.new do |p|
    p.on("--seeds=N", Integer) { |v| o[:seeds] = v }
    p.on("--start=S", Integer) { |v| o[:start] = v }
    p.on("--exec") { o[:exec] = true }
    p.on("--keep=DIR") { |v| o[:keep] = v }
    p.on("-v") { o[:verbose] = true }
  end.parse!(ARGV)
  exit(UopGen::Fuzz.run(**o).zero? ? 0 : 1)
end
