#!/usr/bin/env ruby
# The SPIR-V emitter of the SYCL path, as scripts/sycl-build.rb and tests/gpu/ggml/sweep.sh run it:
#   scripts/spirv-emit.rb [--kernel-cl] --manifest=FILE FILE.ir > out.spv
# It runs scripts/pathb-spirv-emit.rb through scripts/mrb.rb: the native build when it is fresh, else CRuby. The native build
# is about twice as fast again (docs/notes/sycl-vulkan.md):
#   bundle exec scripts/setup-mrbbc-scripts.rb --script=pathb-spirv-emit
# NFCXX_SPIRV_RUBY names another interpreter to run the script with.
require_relative 'tool-ensure'

ROOT = File.expand_path('..', __dir__)
rb = ENV['NFCXX_SPIRV_RUBY'].to_s
rb = File.join(ROOT, 'scripts/mrb.rb') if rb.empty?
ToolEnsure.exec_program(rb, File.join(ROOT, 'scripts/pathb-spirv-emit.rb'), *ARGV)
