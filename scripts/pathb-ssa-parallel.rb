# Rust driver only. Optimize independent functions after module conversion,
# preserving their original order for pruning, layout and code generation.
require_relative "parallel_map"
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

  # The groups' functions converted by processes beside each other; nil, for the serial implementation, when one is missing.
  def parallel_results(forms, groups)
    done, missing = ParallelMap.run(groups, groups.size, here: false) { |indices| indices.map { |i| optimize_ssa_function(forms[i]) } }
    return nil unless missing.empty?

    output = forms.map { |form| [form] }
    groups.each_with_index do |indices, g|
      indices.each_with_index { |i, j| output[i] = done[g][j] }
    end
    output.flatten(1)
  end
end
$ssa_form_hooks = true   # the converted functions are passed on as forms (scripts/pathb-ssa-build)
extend PathbSsaParallel
