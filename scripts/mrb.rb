#!/usr/bin/env ruby
# Run one of the build's Ruby scripts: scripts/mrb.rb script.rb [args...]
# The script runs as its native mrbbc build when it has one that is built and fresh (scripts/nfcxx-mrbbc.rb:
# pathb-qbe-emit.rb, pathb-ir-opt.rb and MRB_SCRIPT_LIST; bundle exec ruby scripts/setup-mrbbc-scripts.rb --mrb-scripts),
# else under CRuby, the build's bootstrap dependency: the Ruby running this launcher (docs/notes/mruby-scripting.md,
# "Stage 8").
#   NFCXX_MRB_BACKEND  auto (the default), ruby (always CRuby) or mrbbc (the native build, else exit 1)
#   MRB                an mruby interpreter to run the script on instead (a test reference: build/mruby-tool/bin/mruby,
#                      scripts/setup-mruby.sh); it must be executable, nothing is built for it
require 'rbconfig'
require_relative 'tool-ensure'
require_relative 'nfcxx-mrbbc'

mrb_env = ENV['MRB'].to_s
# --which SCRIPT: print the native build this launcher would run for SCRIPT (nothing when it would run CRuby or $MRB),
# so a test that runs the script once per case resolves it once and calls the executable itself, without starting
# Ruby for this launcher each time.
if ARGV.first == '--which'
  abort 'usage: scripts/mrb.rb --which SCRIPT' unless ARGV.size == 2
  exit 0 unless mrb_env.empty?
  begin
    native = NfcxxMrbbc.mrb_exe(ARGV[1])
  rescue NfcxxMrbbc::Unavailable => e
    $stderr.puts e.message
    exit 1
  end
  puts native if native
  exit 0
end
unless mrb_env.empty?
  unless File.executable?(mrb_env)
    $stderr.puts "mrb: #{mrb_env} is not executable"
    exit 1
  end
  ToolEnsure.exec_program(mrb_env, *ARGV)
end
unless ARGV.empty?
  begin
    native = NfcxxMrbbc.mrb_exe(ARGV[0])
  rescue NfcxxMrbbc::Unavailable => e
    $stderr.puts e.message
    exit 1
  end
  ToolEnsure.exec_program(native, *ARGV.drop(1)) if native
end
ToolEnsure.exec_program(RbConfig.ruby, *ARGV)
