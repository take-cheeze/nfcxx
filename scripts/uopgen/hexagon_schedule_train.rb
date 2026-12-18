#!/usr/bin/env ruby
# frozen_string_literal: false
# Training the Hexagon schedule policy (hexagon_schedule.rb) on the framework of decide.rb: the reward of a policy on a graph is the
# fraction of packets it saves under qemu-hexagon (docs/notes/uop-hexagon-measure.md) over the plain program, with the outputs of the
# two checked equal. Packets are an in-order core's cycles without stalls: prefetch and DMA cost packets and win nothing here (qemu
# has no cache), so this learns what qemu can see (vectors, tiling); a device would need its own reward.
#
#   ruby scripts/uopgen/hexagon_schedule_train.rb [--algo=bc|ppo|bc+ppo] [--seed=N] [--train=N] [--test=N] [--out=FILE.onnx]
#
# Needs clang with the Hexagon target, build/hexagon/rt.s (scripts/setup-hexagon-rt.sh) and qemu-hexagon (NFCUOP_HEXAGON_QEMU, or
# build/hexagon/qemu/usr/bin/qemu-hexagon-static from Ubuntu's qemu-user-static). The corpus is the validator fuzzer's graphs (fuzz.rb).
require "open3"
require "optparse"
require "stringio"
require "tmpdir"
require_relative "fuzz"
require_relative "hexagon_schedule"
require_relative "render"

module UopGen
  module HexSchedule
    ROOT = File.expand_path("../..", __dir__)

    # Packets executed by the program a policy makes of a graph, memoized per set of actions.
    class Packets
      attr_reader :runs

      def initialize(clang: ENV.fetch("NFCUOP_HEXAGON_CC", "clang"), qemu: ENV["NFCUOP_HEXAGON_QEMU"], rt: File.join(ROOT, "build/hexagon/rt.s"),
                     flatlink: File.join(ROOT, "tests/hexagon/flatlink.rb"))
        @clang = clang
        @qemu = qemu || File.join(ROOT, "build/hexagon/qemu/usr/bin/qemu-hexagon-static")
        @rt, @flatlink = rt, flatlink
        [@qemu, @rt, @flatlink].each { |f| raise "hexagon schedule: #{f} is missing (docs/notes/uop-hexagon-measure.md)" unless File.exist?(f) }
        @dir = Dir.mktmpdir("hexsched")
        at_exit { FileUtils.rm_rf(@dir) }
        @memo = {}
        @runs = 0
      end

      def harness(graph)
        vars = graph.nodes.select { |u| u.op == "VAR" }.to_h { |u| [u.name, u] }
        h = +"\nstatic long nfc_sys3(long n, long a, long b, long c) {\n  register long r6 __asm__(\"r6\") = n; register long r0 __asm__(\"r0\") = a;\n"
        h << "  register long r1 __asm__(\"r1\") = b; register long r2 __asm__(\"r2\") = c;\n"
        h << "  __asm__ volatile(\"trap0(#0)\" : \"+r\"(r0) : \"r\"(r6), \"r\"(r1), \"r\"(r2) : \"memory\"); return r0;\n}\n"
        h << "void* memcpy(void* d, const void* s, __SIZE_TYPE__ n) { char* p = d; const char* q = s; while (n--) *p++ = *q++; return d; }\n"
        h << "void* memset(void* d, int c, __SIZE_TYPE__ n) { char* p = d; while (n--) *p++ = (char)c; return d; }\n"
        h << "void* __hexagon_memcpy_likely_aligned_min32bytes_mult8bytes(void* d, const void* s, unsigned n) { return memcpy(d, s, n); }\n"
        h << "static int nfc_io(long sys, int fd, uint8_t* p, long n) {\n  while (n > 0) { long r = nfc_sys3(sys, fd, (long)p, n); if (r <= 0) return 1; p += r; n -= r; }\n  return 0;\n}\n"
        graph.inputs.each_with_index { |nm, k| h << "static uint8_t nfc_in#{k}[#{UopGen.numel(vars[nm].shape) * BYTES[vars[nm].dtype]}] __attribute__((aligned(128)));\n" }
        graph.roots.each_with_index { |u, k| h << "static uint8_t nfc_out#{k}[#{UopGen.numel(u.shape) * BYTES[u.dtype]}] __attribute__((aligned(128)));\n" }
        h << "int main(void) {\n  const void* in[#{[graph.inputs.size, 1].max}] = {0}; void* out[#{[graph.roots.size, 1].max}] = {0};\n"
        graph.inputs.each_index { |k| h << "  if (nfc_io(63, 0, nfc_in#{k}, sizeof nfc_in#{k})) return 101;\n  in[#{k}] = nfc_in#{k};\n" }
        graph.roots.each_index { |k| h << "  out[#{k}] = nfc_out#{k};\n" }
        h << "  int rc = nfcuop_run(in, out);\n  if (rc) return rc;\n"
        graph.roots.each_index { |k| h << "  if (nfc_io(64, 1, nfc_out#{k}, sizeof nfc_out#{k})) return 102;\n" }
        h << "  return 0;\n}\nvoid _start(void) { nfc_sys3(94, main(), 0, 0); for (;;) {} }\n"
      end

      def sh(*cmd, **kw)
        out, st = Open3.capture2e(*cmd, **kw)
        raise "hexagon schedule: #{cmd.first(3).join(" ")} failed:\n#{out.lines.first(5).join}" unless st.success?
        out
      end

      # [packets, output bytes]
      def measure(graph, policy)
        rec = Decide::Recorder.new(policy)
        src = Renderer.new(graph, target: "hexagon", schedule: rec).run.source
        key = [graph.object_id, rec.steps.map(&:last)]
        @memo[key] ||= begin
          @runs += 1
          vars = graph.nodes.select { |u| u.op == "VAR" }.to_h { |u| [u.name, u] }
          d = @dir
          File.write("#{d}/p.c", src + harness(graph))
          cc = [@clang, "--target=hexagon-unknown-linux-musl", "-mv68", "-mhvx", "-mhvx-length=128b", "-ffreestanding", "-fno-pic", "-G0"]
          sh(*cc, "-O2", "-fwrapv", "-ffp-contract=off", "-S", "#{d}/p.c", "-o", "#{d}/p.s")
          File.write("#{d}/all.s", File.read("#{d}/p.s") + "\n" + File.read(@rt))
          sh(*cc, "-c", "#{d}/all.s", "-o", "#{d}/p.o")
          sh("ruby", @flatlink, "#{d}/p.o", "#{d}/p.elf", "_start")
          File.chmod(0o755, "#{d}/p.elf")
          input = graph.inputs.each_with_index.map { |nm, k|
            n = UopGen.numel(vars[nm].shape) * BYTES[vars[nm].dtype]
            s = 1_234_567 + k
            Array.new(n) { s = (s * 1103515245 + 12345) % 2**32; (s >> 16) & 0xff }.pack("C*")
          }.join
          File.binwrite("#{d}/in.bin", input)
          sh("sh", "-c", "#{@qemu} -d in_asm,exec,nochain -D #{d}/q.log #{d}/p.elf < #{d}/in.bin > #{d}/out.bin")
          log = sh("ruby", File.join(ROOT, "scripts/hexagon-qemu-profile.rb"), "#{d}/q.log", "0")
          [log[/packets executed: (\d+)/, 1].to_i, File.binread("#{d}/out.bin")]
        end
      end
    end

    # One graph: the reward of a policy is its saving of packets over the plain program (every kernel scalar-free, untiled, no extras).
    class Env
      attr_reader :graph

      def initialize(graph, packets)
        @graph, @packets = graph, packets
        @base, @out = packets.measure(graph, PLAIN)
      end

      def reward(policy)
        p, out = @packets.measure(@graph, policy)
        raise "hexagon schedule: the program of #{policy.class} computes other outputs than the plain one" unless out == @out
        (@base - p).to_f / @base
      end

      def decisions
        r = Decide::Recorder.new(PLAIN)
        Renderer.new(@graph, target: "hexagon", schedule: r).run
        r.steps.size
      end
    end

    # The graphs of the validator fuzzer that have a kernel to decide about, with seeds `seeds`.
    def self.corpus(seeds, packets)
      seeds.map { |s| Graph.load(StringIO.new(Fuzz.graph(s).to_json)) }.map { |g| Env.new(g, packets) }.select { |e| e.decisions.positive? }
    end
  end
end

if $PROGRAM_NAME == __FILE__
  o = { algo: "bc", seed: 1, train: 40, test: 20, iters: 20, out: nil }
  OptionParser.new do |p|
    p.on("--algo=A", %w[bc ppo bc+ppo]) { |v| o[:algo] = v }
    p.on("--seed=N", Integer) { |v| o[:seed] = v }
    p.on("--train=N", Integer) { |v| o[:train] = v }
    p.on("--test=N", Integer) { |v| o[:test] = v }
    p.on("--iters=N", Integer) { |v| o[:iters] = v }
    p.on("--out=FILE") { |v| o[:out] = v }
  end.parse!(ARGV)
  H = UopGen::HexSchedule
  D = UopGen::Decide
  pk = H::Packets.new
  train = H.corpus((1..o[:train]).to_a, pk)
  test = H.corpus((100_000...100_000 + o[:test]).to_a, pk)
  puts "schedule corpus: #{train.size} training graphs, #{test.size} held out (#{pk.runs} programs measured)"
  rng = Random.new(o[:seed])
  net = nil
  net, = D::Train.bc_max(H::SCHEDULE, train, H.baselines, rng, log: $stdout) if o[:algo].start_with?("bc")
  net = D::Train.ppo(H::SCHEDULE, train, rng, init: net, iters: o[:iters], log: $stdout) if o[:algo].end_with?("ppo")
  puts "held-out graphs, reward = packets saved over the plain program (qemu-hexagon):"
  H.baselines.each { |n, pol| D::Train.report($stdout, n, pol, test) }
  D::Train.report($stdout, "learned (#{o[:algo]})", net, test)
  if o[:out]
    if o[:out].end_with?(".onnx") then require_relative "decide_onnx"; D::Onnx.write(net, o[:out])
    else File.write(o[:out], net.to_json)
    end
  end
end
