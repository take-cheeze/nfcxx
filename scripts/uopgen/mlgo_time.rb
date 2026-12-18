# A measured reward for the fusion policy (docs/notes/uop-mlgo.md): the program of a plan compiled with the host's C compiler and timed,
# instead of MLGO.cost's static estimate. The paper's reward comes from compiling the module; this is the closest equivalent here.
# Every program is rendered with canonical NaNs (the configuration a non-default policy runs in), so the reference pays the same.
require "open3"
require "tmpdir"
require_relative "mlgo"
require_relative "render"

module UopGen
  module MLGO
    class Timer
      attr_reader :compiles

      def initialize(cc: ENV.fetch("CC", "cc"), budget: 0.005, repeats: 40)
        @cc, @budget, @repeats = cc, budget, repeats
        @dir = Dir.mktmpdir("mlgo-time")
        @memo = {}
        @compiles = 0
        at_exit { FileUtils.rm_rf(@dir) if @dir }
      end

      # Inputs are a fixed pattern (finite, small), the same for every plan of a graph.
      def harness(graph)
        vars = graph.nodes.select { |u| u.op == "VAR" }.to_h { |u| [u.name, u] }
        l = +"#include <stdint.h>\n#include <stdio.h>\n#include <time.h>\nint nfcuop_run(const void* const* in, void* const* out);\nint main(void) {\n"
        graph.inputs.each_with_index do |n, k|
          bytes = UopGen.numel(vars[n].shape) * BYTES[vars[n].dtype]
          l << "  static unsigned char i#{k}[#{bytes + 8}] __attribute__((aligned(8)));\n"
          l << "  for (int b = 0; b + 4 <= #{bytes}; b += 4) { float v = (float)(((b / 4) * 7) % 13) * 0.1f - 0.6f; __builtin_memcpy(&i#{k}[b], &v, 4); }\n"
        end
        graph.roots.each_with_index { |u, k| l << "  static unsigned char o#{k}[#{UopGen.numel(u.shape) * BYTES[u.dtype] + 8}] __attribute__((aligned(8)));\n" }
        l << "  const void* in[] = {#{graph.inputs.each_index.map { |k| "i#{k}" }.join(", ")}#{graph.inputs.empty? ? "0" : ""}};\n"
        l << "  void* out[] = {#{graph.roots.each_index.map { |k| "o#{k}" }.join(", ")}};\n"
        l << "  nfcuop_run(in, out);\n  struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a); long reps = 0;\n"
        l << "  do { for (int r = 0; r < 10; r++) nfcuop_run(in, out); reps += 10; clock_gettime(CLOCK_MONOTONIC, &b); }\n"
        l << "  while ((b.tv_sec - a.tv_sec) + (b.tv_nsec - a.tv_nsec) * 1e-9 < #{@budget});\n"
        l << "  printf(\"%g\\n\", ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / reps);\n  return 0;\n}\n"
      end

      # Nanoseconds per run of the plan the policy makes of the graph (the least of several measurements), memoized per plan.
      def time(graph, policy)
        key = [graph.object_id, MLGO.plan(graph, policy).trajectory.map { |_, s| s ? 1 : 0 }.join]
        @memo[key] ||= begin
          src = Renderer.new(graph, fusion: policy, canon_nan: true).run.source
          File.write(File.join(@dir, "p.c"), src)
          File.write(File.join(@dir, "m.c"), harness(graph))
          exe = File.join(@dir, "p")
          _, err, st = Open3.capture3(@cc, "-O2", "-w", "-o", exe, File.join(@dir, "p.c"), File.join(@dir, "m.c"), "-lm")
          raise "mlgo timer: #{err.lines.first(3).join}" unless st.success?
          @compiles += 1
          Array.new(@repeats) { Open3.capture2(exe)[0].to_f }.min
        end
      end

      # The reward: the saving over storing every shared node, measured.
      def reward(graph, policy, base)
        (base - time(graph, policy)) / base
      end
    end
  end
end
