#!/usr/bin/env ruby
# frozen_string_literal: true

# One mruby script as a bc2cpp closed world (the script-world build kind; docs/notes/bc2cpp-migration.md, "Adding a
# world"): builds the script as a native executable via mrbbc + Path B + QBE, checks that stdout, stderr, and exit
# status match CRuby over every case, and times both on the benchmark arguments.
#
#   ruby compiled_run.rb --script SCRIPT --tail TEXT --entry EXPR --cases FILE --bench ARGS [--bench ARGS ...]
#     --backend mrbbc (default, or SCRIPT_WORLD_BACKEND)
#     --source PATH (repeatable): dependencies supplied before the program
#     --reference-script PATH: original Ruby entry when --script is a separate compiled entry
#     --cases-format shell|base64-json: base64-json is a JSON array of base64 argv strings per line
#     --script   the script (it must end with --tail)
#     --tail     the script's final statements; they become the body of ScriptWorld.run, with --entry in their place
#     --entry    the expression that runs it and gives the exit status (e.g. main(ARGV))
#     --cases    a file of command lines, one case each (shell words; blank lines and # lines are skipped; a first word
#                `<FILE` gives the run FILE as stdin, otherwise stdin is empty). A line
#                starting with `!` is an uncaught-exception case: stdout and the exit status must match and stderr must
#                match without its backtrace. `{scratch}` in a word is a directory of the case's own, empty at first and one
#                for each side: the case runs twice on each, and the files left there must be the same too
#     --bench    arguments of a timed run (repeatable); --repeat N runs each N times (default 3) and keeps the best;
#                --bench-status N is the exit status a timed run must give (default 0)
#     --jobs N   run N cases at a time (0: one per processor), the CRuby side starting while the native build is made.
require 'optparse'
require_relative 'mrbbc_run'

options = { bench: [], repeat: 3, bench_status: 0, sources: [], cases_format: 'shell',
            backend: ENV.fetch('SCRIPT_WORLD_BACKEND', 'mrbbc') }
OptionParser.new do |o|
  o.on('--backend NAME', %w[mrbbc]) { |v| options[:backend] = v }
  o.on('--source PATH') { |v| options[:sources] << File.expand_path(v) }
  o.on('--reference-script PATH') { |v| options[:reference_script] = File.expand_path(v) }
  o.on('--cases-format NAME', %w[shell base64-json]) { |v| options[:cases_format] = v }
  o.on('--script PATH') { |v| options[:script] = File.expand_path(v) }
  o.on('--tail TEXT') { |v| options[:tail] = v }
  o.on('--entry EXPR') { |v| options[:entry] = v }
  o.on('--cases FILE') { |v| options[:cases] = File.expand_path(v) }
  o.on('--bench ARGS') { |v| options[:bench] << v }
  o.on('--repeat N', Integer) { |v| options[:repeat] = v }
  o.on('--bench-status N', Integer) { |v| options[:bench_status] = v }
  o.on('--chdir DIR') { |v| options[:chdir] = File.expand_path(v) }
  o.on('--jobs N', Integer) { |v| options[:jobs] = v }
end.parse!
%i[script tail entry cases].each { |key| abort "--#{key} is required" unless options[key] }
options[:tail] = options[:tail].gsub('\n', "\n")
abort '--backend must be mrbbc' unless options[:backend] == 'mrbbc'

exit ScriptWorldMrbbcRun.run(options)
