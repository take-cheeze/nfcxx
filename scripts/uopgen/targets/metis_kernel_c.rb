# frozen_string_literal: true
# A kernel's task stream as the C that axkernelcc compiles: the packed words in the core's DDR and a function that patches the
# memory pools' addresses and hands the words to the runtime's task handler (kernsup_aicore/task_handler.h).
require "tmpdir"
require_relative "metis_tasks"

module KernelC
  module_function

  HEADER = %w[utils.h stdint.h stdbool.h stddef.h task_handler.h token_manager.h module.h datapath.h log.h encoding.h
              ctf_trace_utils.h cfunc_handler.h c2c.h].map { |h| "#include <#{h}>\n" }.join
  POOLS = %i[ddr_input ddr_output l1 ddr_constant].freeze # the order of the pool numbers in the packed addresses
  ARGS = %i[ddr_constant ddr_input ddr_output].freeze # the order of the kernel's arguments
  L2 = :l2_constant # one more of both, for a kernel with constants in L2
  CPU = '__attribute__((section(".dea_memory_cpu")))'

  def pools(kernel) = POOLS + (kernel.sizes.key?(L2) ? [L2] : [])
  def args(kernel) = ARGS + (kernel.sizes.key?(L2) ? [L2] : [])

  # barrier: the number of cores that all have to arrive before the kernel starts (its input is the others' output)
  def source(name, kernel, barrier: nil)
    base = MetisTasks::L1_TOP - kernel.l1
    raise ArgumentError, "#{name}: #{kernel.l1} bytes of L1" if kernel.l1 > MetisTasks::L1_SIZE - 4096
    words, chunks = MetisTasks.pack(kernel.tasks, pools(kernel).to_h { |p| [p, p == :l1 ? base : nil] })
    all = pools(kernel)
    args = args(kernel)
    pools = all.map do |p|
      l1 = p == :l1
      "  { .name = #{name}_name_#{p}, .addr = #{l1 ? format("0x%X", base) : "0"}, .size = #{l1 ? kernel.l1 : kernel.sizes.fetch(p)} },\n"
    end
    <<~C
      #{all.map { |p| "#{CPU} static char #{name}_name_#{p}[] = \"#{name}_#{p}\";" }.join("\n")}
      #{CPU} static mempool_t #{name}_pools[] = {
      #{pools.join}};
      __attribute__((section(".dea_memory"), aligned(64))) static const uint64_t #{name}_words[] = {
      #{words.each_slice(6).map { |s| "  #{s.map { |w| format("0x%X", w) }.join(", ")},\n" }.join}};
      #{CPU} static size_t #{name}_chunks[] = { #{chunks.join(", ")} };
      static task_handler_stream_t #{name}_stream = {
        .chunks = (const task_handler_chunk_t*) #{name}_words,
        .stream_size = sizeof(#{name}_words),
        .chunk_sizes = #{name}_chunks,
        .chunk_count = #{chunks.size},
        .chunk_size_limit = #{MetisTasks::CHUNK},
      };

      int #{name}(uint32_t arg_count, uint64_t args[]) {
      #{"  if (c2c_init() != 0) { return -1; }\n  c2c_barrier(#{barrier});" if barrier}
        ecall_dcache_enable();
        if (arg_count != #{args.size}) { return -1; }
      #{args.each_with_index.map { |a, i| "  #{name}_pools[#{all.index(a)}].addr = args[#{i}];" }.join("\n")}
        ctf_trace_utils_init();
        mempool_init(#{name}_pools, #{all.size});
        task_handler_init();
        uint64_t start = read_csr(cycle);
        TRACE_MK_KERNEL_START();
        task_handler_status_t status = task_handler_run_stream(TASK_HANDLER_STREAM_MODE_SW, &#{name}_stream, 0, 0);
        TRACE_MK_KERNEL_END();
        uint64_t end = read_csr(cycle);
        LOG_WRN("[M] #{name} %lu cycles", end - start);
        return (int)status;
      }
    C
  end

  # kernels: { name => Kernel }, barrier: { name => cores }
  def program(kernels, barrier: {})
    HEADER + kernels.map { |n, k| "\n#{source(n.to_s, k, barrier: barrier[n])}" }.join
  end

  # The core's ELF, by the SDK's C compiler (a native program; its linker is beside it).
  def compile(source, axkernelcc)
    Dir.mktmpdir do |dir|
      File.write("#{dir}/model.c", source)
      path = axkernelcc.include?("/") ? { "PATH" => "#{File.dirname(File.expand_path(axkernelcc))}:#{ENV.fetch("PATH")}" } : {}
      ok = system(path, axkernelcc, "-o", "#{dir}/model.elf", "-t", "omega-aicore", "#{dir}/model.c", %i[out err] => "#{dir}/log")
      raise "#{axkernelcc}: #{ok.nil? ? "not found" : File.read("#{dir}/log")}" unless ok
      File.binread("#{dir}/model.elf")
    end
  end
end
