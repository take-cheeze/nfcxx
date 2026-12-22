#!/usr/bin/env ruby
# frozen_string_literal: true

# How much of Discourse's plain-Ruby library mrbbc lowers, file by file (docs/notes/mrbbc-pathb.md, "Discourse census").
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_census.rb [--world gemfile|lib] [--max-refusals N] [--max-own N] [--refusals]
#                                                           [--require-checkout] [--manifest FILE]
#     --world gemfile|lib  gemfile (the default when the boot manifest exists): the whole production boot, every Gemfile
#                          dependency it loads included, compiled as ONE closed program (scripts/discourse-world-sources.rb),
#                          run with the Ruby that booted; lib: each lib/**/*.rb alone (the default without a manifest). --only,
#                          --names, --max-own and --jobs' grouping apply to lib.
#                                                           [--only GLOB] [--jobs N] [--names N]
#     --max-refusals N    fail (exit 1) when there are more than N refusals in all: a guard for progress
#     --max-own N         fail (exit 1) when more than N of them are mrbbc's own (forms, opcodes and mruby core methods)
#     --refusals          also print every refusal line, prefixed with its file
#     --require-checkout  fail (exit 1) when the checkout is absent and cannot be fetched, instead of skipping
#     --only GLOB         only the files under lib/ that match GLOB (File.fnmatch with FNM_PATHNAME|FNM_EXTGLOB, e.g. 'lib/auth/**')
#     --jobs N            compile and lower N files at a time (default: the number of processors)
#     --names N           list the N names most refused of each kind of method (default 40 for mruby's and CRuby's, 25 others)
#   Environment: DISCOURSE_CHECKOUT (an existing checkout of the pin, e.g. scripts/discourse-discover.sh's
#   build/discourse-discovery/source; default build/discourse-census/upstream, fetched shallow at worlds/discourse/PIN and reused),
#   MRBC (a C mrbc to compile with, which reads a block's `it` as a method call; default the Ruby emitter bc2cpp/tools/mrbc_rb in
#   process with --mruby41: CRuby 3.4's implicit block parameter `it` and `"#@ivar"` interpolation, as the other Discourse
#   tests compile),
#   BC2CPP_MRBBC_LOWER (default build/mrbbc/mrbbc_lower, built by scripts/setup-mrbbc.sh when missing).
#
# The world is every lib/**/*.rb at the pin, each compiled alone (no file is concatenated with another and nothing is
# required), then lowered by `mrbbc_lower --report-all`. A file the compiler refuses is counted as "not compiled", not as a
# refusal. There are no native gems to pass (--native-method), so a call of a method the file does not define is refused,
# whoever defines it. The report sorts the refusals that name a method by that name, first match wins:
#   mruby core      the pinned mruby has a method of that name (tests/mrbbc/runtime/mrbbc_builtin_names.inc, the names of its
#                   src/, mrbgems/ and mrblib/ that the lowering and the runtime go by): a builtin mrbbc lacks
#   CRuby core      only CRuby's core (ruby --disable-gems) has one: a builtin mruby lacks too; `it` (a block's implicit
#                   parameter in CRuby 3.4, a method call to mruby's parser) counts here when MRBC compiles (the emitter's
#                   --mruby41 makes it the block's parameter)
#   Discourse       a `def`, attr_*, alias or delegate of that name is in another file of lib/ or app/: the closed world
#                   would have it once the files are compiled together
#   external        none of these: Rails, ActiveSupport and the other gems
# The refusals that name no method (opcodes, forms: rescue shapes, block parameters, ...) and those of mruby core methods are
# mrbbc's own; the rest are dependencies of the file. A name is only a name: `name` on a record counts as Module#name.
# Skips (exit 0) when there is no checkout and it cannot be fetched.
require 'etc'
require 'fileutils'
require 'json'
require 'open3'
require 'optparse'
require 'rbconfig'
require 'set'
require 'stringio'
require 'tmpdir'

ROOT = File.expand_path('../..', __dir__)
options = { jobs: Etc.nprocessors }
OptionParser.new do |o|
  o.on('--max-refusals N', Integer) { |v| options[:max] = v }
  o.on('--max-own N', Integer) { |v| options[:max_own] = v }
  o.on('--refusals') { options[:refusals] = true }
  o.on('--require-checkout') { options[:require] = true }
  o.on('--only GLOB') { |v| options[:only] = v }
  o.on('--jobs N', Integer) { |v| options[:jobs] = [v, 1].max }
  o.on('--names N', Integer) { |v| options[:names] = v }
  o.on('--world WORLD', %w[gemfile lib]) { |v| options[:world] = v }
  o.on('--manifest FILE') { |v| options[:manifest] = File.expand_path(v) }
end.parse!

require_relative '../../scripts/discourse-world-sources'
manifest = options[:manifest] || DiscourseWorldSources::MANIFEST
options[:world] ||= File.file?(manifest) && !options[:only] ? 'gemfile' : 'lib'

# The Gemfile world: the files that compile alone, then all of them as one program, lowered with --report-all.
if options[:world] == 'gemfile'
  abort "no boot manifest at #{manifest}: run scripts/discourse-discover.sh (or --world lib)" unless File.file?(manifest)
  lower = ENV.fetch('BC2CPP_MRBBC_LOWER', File.join(ROOT, 'build/mrbbc/mrbbc_lower'))
  abort 'run scripts/setup-mrbbc.sh first' unless File.executable?(lower)
  mrbc = File.join(ROOT, 'bc2cpp/tools/mrbc_rb/bin/mrbc_rb')
  files, dropped = DiscourseWorldSources.list(manifest)
  Dir.mktmpdir('mrbbc-discourse-world') do |dir|
    queue = Queue.new
    files.each_with_index { |file, i| queue << [file, i] }
    queue.close
    failed = Queue.new
    Array.new(options[:jobs]) do
      Thread.new do
        while (file, i = queue.pop)
          out = File.join(dir, "#{i}.mrb")
          _, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, mrbc, '--mruby41', '-o', out, file)
          failed << [file, err[/Unsupported\([^)]*\)/] || err.lines.first.to_s.strip[0, 120]] unless status.success?
          File.delete(out) if File.file?(out)
        end
      end
    end.each(&:join)
    bad = Array.new(failed.size) { failed.pop }.to_h
    good = files - bad.keys
    world = File.join(dir, 'world.mrb')
    _, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, mrbc, '--mruby41', '-o', world, *good)
    abort "the world does not compile:\n#{err[0, 2000]}" unless status.success?

    report, err, status = Open3.capture3(lower, '--report-all', world)
    abort "mrbbc_lower failed on the world:\n#{err[0, 2000]}" unless [0, 3].include?(status.exitstatus)

    lines = report.lines(chomp: true)
    puts "world: gemfile (#{manifest}); files #{files.size}, not compiled #{bad.size}; left out " +
         dropped.map { |k, v| "#{k} #{v}" }.join(', ')
    bad.values.tally.sort_by { |why, n| [-n, why] }.each { |why, n| puts format('%4d  %s', n, why) }
    puts err[/report: .*/]
    lines.map { |l| l.sub(/\A.*?: (?:refused|stopped): /, '').sub(/ \(pc \d+\)\z/, '').gsub(/'[^']*'/, "'X'") }
         .tally.sort_by { |why, n| [-n, why] }.first(15).each { |why, n| puts format('%4d  %s', n, why[0, 150]) }
    puts lines if options[:refusals]
    exit(options[:max_refusals] && lines.size > options[:max_refusals] ? 1 : 0)
  end
end

pin = File.read(File.join(ROOT, 'worlds/discourse/PIN')).strip
skip = lambda do |why|
  if options[:require]
    puts "FAIL #{why}"
    exit 1
  end
  puts "SKIP #{why}"
  exit 0
end
git = ->(dir, *args) { Open3.capture3('git', '-C', dir, *args) }

if ENV['DISCOURSE_CHECKOUT']
  checkout = File.expand_path(ENV.fetch('DISCOURSE_CHECKOUT'))
  skip.call("DISCOURSE_CHECKOUT=#{checkout} has no lib/") unless File.directory?(File.join(checkout, 'lib'))
else
  checkout = File.join(ROOT, 'build/discourse-census/upstream')
  head, = git.call(checkout, 'rev-parse', 'HEAD') if File.directory?(File.join(checkout, '.git'))
  unless head&.strip == pin
    # the shallow fetch of scripts/discourse-discover.sh, checked out as it is upstream (no overlay)
    FileUtils.mkdir_p(checkout)
    system('git', 'init', '-q', checkout, exception: false) unless File.directory?(File.join(checkout, '.git'))
    _, have = git.call(checkout, 'cat-file', '-e', "#{pin}^{commit}")
    unless have.empty?
      _, err, status = git.call(checkout, 'fetch', '-q', '--depth=1', 'https://github.com/discourse/discourse.git', pin)
      skip.call("cannot fetch Discourse #{pin[0, 12]}: #{err.lines.last&.strip}") unless status.success?
    end
    _, err, status = git.call(checkout, '-c', 'advice.detachedHead=false', 'checkout', '-q', '--force', pin)
    skip.call("cannot check out Discourse #{pin[0, 12]}: #{err.strip}") unless status.success?
  end
end
head, = git.call(checkout, 'rev-parse', 'HEAD')
head = head.strip
puts "checkout: #{checkout} at #{head.empty? ? 'an unknown commit' : head[0, 12]}#{head == pin ? ' (the pin)' : " (the pin is #{pin[0, 12]})"}"

def run!(*cmd, **opts)
  out, err, status = Open3.capture3(*cmd, **opts)
  abort "#{cmd.first(2).join(' ')} failed:\n#{err}#{out}" unless status.success?
  out
end

lower = ENV.fetch('BC2CPP_MRBBC_LOWER', File.join(ROOT, 'build/mrbbc/mrbbc_lower'))
run!(File.join(ROOT, 'scripts/setup-mrbbc.sh')) unless File.executable?(lower)
mrbc = ENV['MRBC']
unless mrbc
  begin
    gem 'prism', '1.9.0'
  rescue Gem::LoadError
    nil
  end
  require_relative '../../bc2cpp/tools/mrbc_rb/cli'
end

files = Dir.glob('lib/**/*.rb', base: checkout).sort
if options[:only]
  files.select! { |f| File.fnmatch?(options[:only], f, File::FNM_PATHNAME | File::FNM_EXTGLOB) }
end
abort 'no files to census' if files.empty?

# Compile and lower one file: { 'compiled' => bool, 'error' => why not, 'functions' => n, 'lines' => [refusal lines] }.
census_one = lambda do |rel, dir|
  src = File.join(checkout, rel)
  rite = File.join(dir, "#{rel.tr('/', '_')}.mrb")
  if mrbc
    _, err, status = Open3.capture3(mrbc, '-o', rite, src)
    error = status.success? ? nil : err
  else
    err = StringIO.new
    status = begin
      MrbcRb::Cli.run(['--mruby41', '-o', rite, src], stdin: StringIO.new, stdout: StringIO.new, stderr: err, env: {}, prog: 'mrbc_rb')
    rescue StandardError, SystemStackError => e
      err.puts("#{e.class}: #{e.message}")
      1
    end
    error = status.zero? ? nil : err.string
  end
  next { 'compiled' => false, 'error' => error.to_s } if error || !File.file?(rite)

  out, err, status = Open3.capture3(lower, '--report-all', rite)
  File.delete(rite)
  next { 'compiled' => true, 'lower_error' => err } unless [0, 3].include?(status.exitstatus)

  functions = err[/report: \d+ refusals in \d+ of (\d+) functions/, 1].to_i
  { 'compiled' => true, 'functions' => functions, 'lines' => out.lines(chomp: true) }
end

results = {}
Dir.mktmpdir('mrbbc-discourse-census') do |dir|
  slices = files.each_slice((files.size + options[:jobs] - 1) / options[:jobs]).to_a
  pids = slices.each_with_index.map do |slice, i|
    fork do
      part = slice.to_h { |rel| [rel, census_one.call(rel, dir)] }
      File.write(File.join(dir, "part#{i}.json"), JSON.generate(part))
      exit!(0)
    end
  end
  pids.each_with_index do |pid, i|
    Process.wait(pid)
    abort "census worker #{i} failed" unless $?.success?
    results.merge!(JSON.parse(File.read(File.join(dir, "part#{i}.json"))))
  end
end

# Every refusal: [file, function label, the reason with the function and pc taken out, method name or nil].
refusals = results.flat_map do |rel, r|
  (r['lines'] || []).map do |line|
    fn = line[/\A\S+? \(([^)]*)\):/, 1] || line[/\A(\S+?):/, 1]
    reason = line.sub(/\A\S+?(?: \([^)]*\))?: refused: /, '').sub(/ \(pc \d+\)\z/, '').sub(/\bmrb_[mkb]\d+\b/, 'the function')
    pc = line[/\(pc (\d+)\)\z/, 1]
    name = reason[/\bmethod '((?:[^'\\]|\\.)*)'/, 1]
    [rel, fn, reason, name, pc]
  end
end

# Which method names mruby core, CRuby core and the rest of Discourse have.
names = refusals.filter_map { |r| r[3] }.uniq.sort
# mruby's builtin method names, as the lowering and the runtime know them (every name of the pinned mruby's src/, mrbgems/ and
# mrblib/; a superset of the interpreter build's)
mruby_core = File.read(File.join(ROOT, 'tests/mrbbc/runtime/mrbbc_builtin_names.inc')).scan(/^\s*"((?:[^"\\]|\\.)*)",/)
                 .map { |m| m.first.gsub(/\\(.)/, '\\1') }.to_set
CRUBY_PROBE = <<~'RUBY'
  have = Set.new
  ObjectSpace.each_object(Module) do |m|
    have.merge(m.instance_methods(false)).merge(m.private_instance_methods(false)).merge(m.protected_instance_methods(false))
    have.merge(m.singleton_class.instance_methods(false)).merge(m.singleton_class.private_instance_methods(false))
  end
  ARGV.each { |n| puts n if have.include?(n.to_sym) }
RUBY
cruby_core = run!(RbConfig.ruby, '--disable-gems', '-e', CRUBY_PROBE, '--', *names).lines(chomp: true).to_set

require 'prism'
discourse_defs = Set.new
attr_writers = %i[attr_writer attr_accessor mattr_writer mattr_accessor cattr_writer cattr_accessor thread_mattr_accessor
                  class_attribute]
attr_readers = %i[attr_reader attr_accessor mattr_reader mattr_accessor cattr_reader cattr_accessor thread_mattr_accessor
                  class_attribute delegate alias_method define_method define_singleton_method]
Dir.glob('{lib,app}/**/*.rb', base: checkout).each do |rel|
  todo = [Prism.parse_file(File.join(checkout, rel)).value]
  until todo.empty?
    node = todo.pop
    next unless node

    case node
    when Prism::DefNode then discourse_defs << node.name.to_s
    when Prism::AliasMethodNode
      discourse_defs << node.new_name.unescaped if node.new_name.respond_to?(:unescaped)
    when Prism::CallNode
      if node.receiver.nil? && (attr_readers.include?(node.name) || attr_writers.include?(node.name))
        args = node.arguments&.arguments || []
        args = args.first(1) if %i[alias_method define_method define_singleton_method].include?(node.name)
        args.grep(Prism::SymbolNode).each do |sym|
          discourse_defs << sym.unescaped if attr_readers.include?(node.name)
          discourse_defs << "#{sym.unescaped}=" if attr_writers.include?(node.name)
        end
      end
    end
    todo.concat(node.compact_child_nodes)
  end
end

bucket_of = lambda do |name|
  next 'own' if name.nil?
  # Ruby 3.4's `it` block parameter: mruby's parser (and so the compiler) makes it a self call of a method `it`
  next 'CRuby core' if name == 'it'
  next 'mruby core' if mruby_core.include?(name)
  next 'CRuby core' if cruby_core.include?(name)
  next 'Discourse' if discourse_defs.include?(name)

  'external'
end
BUCKETS = ['own', 'mruby core', 'CRuby core', 'Discourse', 'external'].freeze
TITLES = {
  'own' => "mrbbc's own: refusals that name no method (opcodes and forms)",
  'mruby core' => "mrbbc's own: methods of mruby core (builtins mrbbc lacks, or lacks in this form)",
  'CRuby core' => 'methods of CRuby core only (mruby lacks them too), and the `it` block parameter a C mrbc (MRBC) parses as a call',
  'Discourse' => 'methods another Discourse file defines (lib/ or app/)',
  'external' => 'external: methods of Rails, ActiveSupport and the other gems'
}.freeze

compiled = results.select { |_, r| r['compiled'] }
not_compiled = results.reject { |_, r| r['compiled'] }
lower_failed = compiled.select { |_, r| r['lower_error'] }
functions = compiled.sum { |_, r| r['functions'] || 0 }
refused_fns = refusals.map { |r| [r[0], r[1]] }.uniq.size
clean = compiled.count { |_, r| r['lines'] && r['lines'].empty? }
puts "files: #{files.size} (lib/**/*.rb), compiled #{compiled.size}, not compiled #{not_compiled.size}" \
     "#{lower_failed.empty? ? '' : ", not read by mrbbc_lower #{lower_failed.size}"}; #{clean} lower with no refusal"
puts "report: #{refusals.size} refusals in #{refused_fns} of #{functions} functions"

if not_compiled.any?
  why = not_compiled.group_by do |_, r|
    first = r['error'].lines.map(&:strip).find { |l| !l.empty? } || 'no output'
    first.sub(/\A.*?: /, '').sub(/\d+/, 'N')[0, 110]
  end
  puts "not compiled (#{not_compiled.size}):"
  why.sort_by { |w, fs| [-fs.size, w] }.each do |w, fs|
    puts format('%4d  %s  [%s]', fs.size, w, fs.map(&:first).first(3).join(', ') + (fs.size > 3 ? ", ... #{fs.size - 3} more" : ''))
  end
end
lower_failed.each { |rel, r| puts "mrbbc_lower failed on #{rel}: #{r['lower_error'].lines.first&.strip}" }

by_bucket = refusals.group_by { |r| bucket_of.call(r[3]) }
own = (by_bucket['own']&.size || 0) + (by_bucket['mruby core']&.size || 0)
puts "by kind: " + BUCKETS.map { |b| "#{b} #{by_bucket[b]&.size || 0}" }.join(', ') + "; mrbbc's own #{own}"
# The reason with its particulars taken out: numbers, the instruction a class << body has, a catch table's entries.
general = lambda do |reason|
  reason.sub(/a class << body with [A-Z0-9_]+ \((.*?); pc \d+\)/, 'a class << body with another instruction (\\1)')
        .gsub(/ \(\d+ entries(?: \[[^\]]*\])*\)/, '').sub(/\Aa method \S+ has/, 'a method has')
        .sub(/\Amrb_irep_\d+:/, 'the function:').gsub(/\b\d+\b/, 'N')
end
where = ->(rs) { rs.map { |r| "#{r[0].delete_prefix('lib/')}:#{r[1]}" }.uniq }
BUCKETS.each do |b|
  rs = by_bucket[b] || []
  next if rs.empty?

  puts "#{TITLES.fetch(b)}: #{rs.size}"
  if b == 'own'
    rs.group_by { |r| general.call(r[2]) }.sort_by { |reason, g| [-g.size, reason] }.each do |reason, g|
      locs = where.call(g)
      puts format('%5d  %s  [%s]', g.size, reason, locs.first(3).join(', ') + (locs.size > 3 ? ", ... #{locs.size - 3} more" : ''))
    end
  else
    # by the form of the refusal, with the name taken out, then the names most refused
    rs.group_by { |r| r[2].sub(/\bmethod '(?:[^'\\]|\\.)*'/, "method '...'") }.sort_by { |f, g| [-g.size, f] }.each do |form, g|
      puts format('%5d  %s', g.size, form)
    end
    top = rs.group_by { |r| r[3] }.sort_by { |n, g| [-g.size, n] }
    shown = options[:names] || (b == 'external' || b == 'Discourse' ? 25 : 40)
    top.first(shown).each do |n, g|
      locs = where.call(g)
      puts format('       %4d  %-28s [%s]', g.size, n, locs.first(2).join(', ') + (locs.size > 2 ? ", ... #{locs.size - 2} more" : ''))
    end
    puts "              ... #{top.size - shown} more names" if top.size > shown
  end
end
refusals.each { |r| puts "  #{r[0]}: #{r[1]}: #{r[2]}#{r[4] ? " (pc #{r[4]})" : ''}" } if options[:refusals]
status = 0
if options[:max] && refusals.size > options[:max]
  puts "FAIL #{refusals.size} refusals, more than --max-refusals #{options[:max]}"
  status = 1
end
if options[:max_own] && own > options[:max_own]
  puts "FAIL #{own} of mrbbc's own refusals, more than --max-own #{options[:max_own]}"
  status = 1
end
exit status
