# Rust driver only. Optimize independent functions after module conversion,
# preserving their original order for pruning, layout and code generation.
require "etc"

module PathbSsaParallel
  def optimize_ssa_functions(forms)
    jobs = [ENV.fetch("NFCXX_SSA_JOBS", "4").to_i, Etc.nprocessors].min
    return super if jobs < 2 || forms.size < 8 || !Process.respond_to?(:fork)

    weights = {}
    forms.each_with_index do |form, i|
      next if @function_cache&.hit?(form)

      weights[i] = form.sum { |part| part.is_a?(Array) && part.first == "bb" ? part.size : 1 }
    end
    return super if weights.size < 8 || weights.values.sum < 2000

    # Start the largest functions first, distributing by statement count.
    groups = Array.new([jobs, weights.size].min) { [] }
    sizes = Array.new(groups.size, 0)
    weights.sort_by { |_, weight| -weight }.each do |i, weight|
      j = sizes.index(sizes.min)
      groups[j] << i
      sizes[j] += weight
    end
    parallel_results(forms, groups) || super
  end

  private

  # Children only send results through their own private pipes. A failed
  # fork or incomplete result leaves the serial implementation in charge.
  def parallel_results(forms, groups)
    children = []
    output = forms.map { |form| [form] }
    groups.drop(1).each do |indices|
      reader, writer = IO.pipe
      begin
        pid = Process.fork do
          status = 1
          reader.close
          children.each { |_, pipe, _| pipe.close }
          # Batch a whole group so Marshal can share atoms across functions
          # and the parent reads bytes from the pipe in bulk.
          writer.write(Marshal.dump(indices.map { |i| optimize_ssa_function(forms[i]) }))
          writer.close
          status = 0
        ensure
          # The driver's exit handlers belong to the parent.
          exit! status
        end
        children << [pid, reader, indices]
      ensure
        writer.close
        reader.close unless pid
      end
    end
    groups.first.each { |i| output[i] = optimize_ssa_function(forms[i]) }
    children.each do |_, pipe, indices|
      batch = Marshal.load(pipe.read)
      indices.each_with_index { |i, j| output[i] = batch[j] }
    rescue ArgumentError
      # Marshal raises ArgumentError on a truncated record.
      return nil
    end
    output.flatten(1)
  rescue SystemCallError, EOFError
    nil
  ensure
    children.each { |_, pipe, _| pipe.close }
    children.each { |pid, _, _| Process.wait(pid) }
  end
end
$ssa_form_hooks = true   # the converted functions are passed on as forms (scripts/pathb-ssa-build)
extend PathbSsaParallel
