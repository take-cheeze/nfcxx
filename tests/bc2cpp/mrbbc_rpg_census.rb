#!/usr/bin/env ruby
# frozen_string_literal: true

# How much of rpg-maker-clone's closed world mrbbc lowers (docs/notes/mrbbc-pathb.md, "rpg-maker-clone census").
#
#   bundle exec ruby tests/bc2cpp/mrbbc_rpg_census.rb [--max-refusals N] [--natives] [--refusals] [--require-world]
#     --max-refusals N  fail (exit 1) when there are more than N refusals: a guard for progress
#     --natives         also print the native method list, one name per line
#     --refusals        also print every refusal line, as mrbbc_lower --report-all gives it
#     --require-world   fail instead of skipping when the world checkout is absent (CI)
#   Environment: BC2CPP_RPG_DIR (the world checkout; default build/bc2cpp/rpg-maker-clone, made by tests/bc2cpp/fetch.sh),
#   MRBC (the mrbc; default the world's own 3rd/mruby/bin/mrbc, built as tests/bc2cpp/leaf.sh builds it when missing),
#   BC2CPP_MRBBC_LOWER (default build/mrbbc/mrbbc_lower, built by scripts/setup-mrbbc.sh when missing).
#
# The world is the closed build's Ruby: closed_world_mrblib_srcs with no core mrblib (bc2cpp/tools/bc2cpp/compiled_gems.rb),
# concatenated into one program and compiled by the world's mrbc (the fork the world pins: it compiles `defined?` itself,
# where a stock mrbc makes it a call). The native methods are every name the closed build's non-core native gems register
# (the gems of NomethodReviewedProbe.closed_gems outside 3rd/mruby, whose C the mrbbc runtime does not implement: mruby-rgss,
# mruby-lcf, mruby-stringio, mruby-marshal), read from their C/C++ sources by bc2cpp's own scanner
# (extract_native_method_names: mrb_define_*method*, the _id and _raw forms, MRB_MT_ENTRY ROM tables with
# MRB_SYM/SYM_Q/SYM_B/SYM_E/OPSYM) plus the names mrb_define_alias gives. mruby core's natives are the runtime's builtins and
# are not passed. Skips (exit 0) when the world checkout is absent.
require 'etc'
require 'open3'
require 'optparse'
require 'set'
require 'tmpdir'

ROOT = File.expand_path('../..', __dir__)
options = {}
OptionParser.new do |o|
  o.on('--max-refusals N', Integer) { |v| options[:max] = v }
  o.on('--natives') { options[:natives] = true }
  o.on('--refusals') { options[:refusals] = true }
  o.on('--require-world') { options[:require_world] = true }
end.parse!

world = File.expand_path(ENV.fetch('BC2CPP_RPG_DIR', File.join(ROOT, 'build/bc2cpp/rpg-maker-clone')))
unless File.file?(File.join(world, '3rd/mruby/lib/mruby/presym.rb')) && File.directory?(File.join(world, 'mruby-rpg2k/mrblib'))
  msg = "the rpg-maker-clone checkout is absent (#{world}; tests/bc2cpp/fetch.sh makes it)"
  abort msg if options[:require_world]
  puts "SKIP #{msg}"
  exit 0
end
ENV['BC2CPP_WORLD_ROOT'] = world
ENV['BC2CPP_TREE_ROOT'] = File.join(ROOT, 'bc2cpp')
require_relative '../../bc2cpp/tools/bc2cpp/world_root'
require_relative '../../bc2cpp/tools/bc2cpp/compiled_gems'
require_relative '../../bc2cpp/tools/bc2cpp/irep' # unescape_c_string
require_relative '../../bc2cpp/tools/bc2cpp/native_names'
require_relative '../../bc2cpp/tools/bc2cpp/lists_world'
require_relative '../../bc2cpp/tools/bc2cpp/nomethod_reviewed_probe'

pin = File.read(File.join(ROOT, 'tests/bc2cpp/fetch.sh'))[/^rpg_pin=(\h+)/, 1]
head, = Open3.capture2('git', '-C', world, 'rev-parse', 'HEAD')
head = head.strip
puts "world: #{world} at #{head.empty? ? 'an unknown commit' : head[0, 12]}#{head == pin ? ' (the pin)' : " (the pin is #{pin[0, 12]})"}"

def run!(*cmd, **opts)
  out, err, status = Open3.capture3(*cmd, **opts)
  abort "#{cmd.first(2).join(' ')} failed:\n#{err}#{out}" unless status.success?
  out
end

closed_gems = NomethodReviewedProbe.closed_gems(world)
# The Ruby of the closed world, in the build's order: the external gems' mrblib first (the closed build compiles
# mruby-stringio's stringio.rb, whose StringIO#ungetc and StringIO.open the runtime does not have), then the engine gems'.
external = (BC2CPP_EXTERNAL_MRBLIB_GEMS & closed_gems.map(&:first)).flat_map { |n| Dir["#{world}/3rd/#{n}/mrblib/**/*.rb"].sort }
srcs = external + closed_world_mrblib_srcs(world, core_gems: nil)
abort 'no closed-world sources found' if srcs.empty?

# The native gems' sources: every closed gem outside 3rd/mruby (mruby core is the runtime's), mruby-rgss as the build
# compiles it (bc2cpp_rgss_native_srcs leaves out tts.cxx where there is no Tts backend).
build = ListsWorld.name
native_srcs = closed_gems.flat_map do |name, dir|
  next [] if dir.start_with?(File.join(world, '3rd/mruby/'))
  next bc2cpp_rgss_native_srcs(world, build) if name == 'mruby-rgss'

  Dir["#{dir}/src/**/*.{c,cc,cpp,cxx}"]
end.sort
natives = extract_native_method_names(native_srcs).to_set
# What that scanner leaves out: an owner that is another state's class field (`M->array_class`, it takes `mrb->` only), and
# mrb_define_alias's new name (mruby-rgss's `_rgss1_initialize` and `_rgss_native_sort!`, mruby-stringio's `eof`).
name_re = /"((?:[^"\\]|\\.)*)"/
native_srcs.each do |path|
  src = File.read(path)
  src.scan(/mrb_define_(?:method|class_method|module_function|private_method|singleton_method)\s*\(\s*\w+\s*,[^,;]+,\s*#{name_re}/m) do |m|
    natives << unescape_c_string(m.first)
  end
  src.scan(/mrb_define_alias\s*\(\s*\w+\s*,[^,;]+,\s*#{name_re}/m) { |m| natives << unescape_c_string(m.first) }
end
# A registration that wraps a core method the runtime has as a builtin is not a native method of the program: mruby-rgss's
# closed (MRB_VM_FREE) build re-registers Class.new as a warning that then runs the core Class#new.
CORE_WRAPPERS = %w[new].freeze
natives = (natives.to_a - CORE_WRAPPERS).sort
by_gem = native_srcs.group_by { |p| p.delete_prefix("#{world}/").split('/src/').first }
puts "native sources: #{by_gem.map { |g, ps| "#{g} (#{ps.size})" }.join(', ')}"
puts "native methods: #{natives.size}"
natives.each { |n| puts "  #{n}" } if options[:natives]

mrbc = ENV.fetch('MRBC', File.join(world, '3rd/mruby/bin/mrbc'))
unless File.executable?(mrbc)
  abort "MRBC=#{mrbc} is not executable" if ENV.key?('MRBC')
  # tests/bc2cpp/leaf.sh's build of the world's mrbc
  run!({ 'MRUBY_CONFIG' => File.join(ROOT, 'bc2cpp/tools/optcarrot_probe/mruby_build_config.rb'), 'LD' => nil },
       'rake', "-j#{Etc.nprocessors}", chdir: File.join(world, '3rd/mruby'))
end
lower = ENV.fetch('BC2CPP_MRBBC_LOWER', File.join(ROOT, 'build/mrbbc/mrbbc_lower'))
run!(File.join(ROOT, 'scripts/setup-mrbbc.sh')) unless File.executable?(lower)

lines = summary = nil
Dir.mktmpdir('mrbbc-rpg-census') do |dir|
  program = File.join(dir, 'rpg.rb')
  File.write(program, srcs.map { |p| File.read(p).chomp + "\n" }.join)
  rite = File.join(dir, 'rpg.mrb')
  run!(mrbc, '-o', rite, program)
  out, err, status = Open3.capture3(lower, *natives.map { |n| "--native-method=#{n}" }, '--report-all', rite)
  abort "mrbbc_lower failed (#{status.exitstatus}):\n#{err}" unless [0, 3].include?(status.exitstatus)
  lines = out.lines(chomp: true)
  summary = err.lines.grep(/^report:/).last&.chomp
end
puts "sources: #{srcs.size} Ruby files (#{srcs.group_by { |p| p.delete_prefix("#{world}/").split('/').first }.map { |g, ps| "#{g} #{ps.size}" }.join(', ')})"
puts summary

# Grouped by reason: the refusal with its pc, the function and the method numbers taken out.
reason = lambda do |line|
  line.sub(/\A\S+?(?: \([^)]*\))?: refused: /, '').sub(/ \(pc \d+\)\z/, '').sub(/\bmrb_[mkb]\d+\b/, 'the function')
end
groups = lines.group_by(&reason).sort_by { |r, ls| [-ls.size, r] }
puts "refusals by reason (#{groups.size}):"
groups.each do |r, ls|
  fns = ls.map { |l| l[/\A\S+?(?: \(([^)]*)\))?:/, 1] || l[/\A(\S+?):/, 1] }.uniq
  puts format('%4d  %s  [%s]', ls.size, r, fns.first(6).join(', ') + (fns.size > 6 ? ", ... #{fns.size - 6} more" : ''))
end
lines.each { |l| puts "  #{l}" } if options[:refusals]
if options[:max] && lines.size > options[:max]
  puts "FAIL #{lines.size} refusals, more than --max-refusals #{options[:max]}"
  exit 1
end
