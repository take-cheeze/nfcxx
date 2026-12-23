#!/usr/bin/env ruby
# frozen_string_literal: true

# mrbbc-eval-units.rb discover [--interp] PROGRAM.rb|SOURCES.txt [-o UNITS.json] [-- ARGS...]
# mrbbc-eval-units.rb manifest MANIFEST.json [-o UNITS.json]
# mrbbc-eval-units.rb generate UNITS.json [-o units.rb]
#
# Prototype of class-scope string eval in a closed world (docs/notes/discourse-closed-world-audit.md, "String eval"). A closed
# program compiles no code at run time, but the strings its boot gives class_eval and module_eval are fixed templates.
#   discover  runs PROGRAM under CRuby with a hook on Module#class_eval and module_eval of a String, and writes each
#             (class name, source) the run evaluated, once, in order: [{"class": "Model", "code": "def a; end"}, ...].
#   generate  writes Ruby source that defines MRBBC_EVAL_UNITS, a Hash of "Class\0source" to a lambda running the source as a
#             class block of that class (`Model.class_eval { ... }`). Compile it before PROGRAM (the units are lambdas, so
#             the classes need not exist yet): the lowering sees the defs in the units as the program's own, and the runtime's
#             class_eval(String) looks the pair up (mrbbc_eval_string) instead of raising NotImplementedError.
#   manifest  takes the strings from a recorded boot instead (scripts/world-discover.rb's manifest.json, which has each string
#             and its class), with their constants and class variables spelled out (scripts/eval_unit_scope.rb). It leaves out,
#             and counts on stderr, a string of an anonymous class and one that defines a constant or a class: those calls
#             still raise NotImplementedError.
#   discover --interp  needs no CRuby: it runs PROGRAM in nfcast-rb (the interpreter of the build) whose runtime, with
#             MRBBC_EVAL_RECORD set, writes each string without a unit to a file and answers nil instead of raising, so the run
#             goes on. A string only reached once an earlier one defined a method is found by iterating to a fixed point: build
#             the units of the strings so far, lower them with the program, run it, and repeat until a run records nothing new.
#             It also finds instance_eval of a class (its units run as `Cls.instance_eval { }`: class methods) and the
#             strings of an anonymous class (Class.new, Struct.new, Module.new), keyed by the order the classes were made in.
# PROGRAM may be a SOURCES LIST (a `.txt`: one path a line, the entry last; scripts/mrbbc-gem-sources.rb writes one, with the
# closed world prelude, tests/mrbbc/runtime/closed_world_prelude.rb, first). --interp compiles every file of it (units first),
# as the build does; the CRuby discovery runs the entry only, as CRuby's own core needs no prelude (and the prelude's no-op
# `autoload` would break CRuby's loading).
# A source that is not a self-contained body (it reads the caller's locals, or needs its file and line) is not a unit: discover
# keeps it, and the lowering or the run reports it. An anonymous class has no name to put before the block: the CRuby
# discovery skips it, and --interp gives it the key "#<anon:N>" (N-th anonymous class made) with a unit that takes the class.
require 'fileutils'
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'

HOOK = <<~'RUBY'
  require 'json'
  module MrbbcEvalRecorder
    UNITS = []
    def self.record(mod, code, kind = 'class_eval')
      name = mod.name
      return if name.nil? || UNITS.any? { |u| u['class'] == name && u['code'] == code && u['kind'] == kind }

      UNITS << { 'kind' => kind, 'class' => name, 'anon' => 0, 'code' => code }
    end

    def class_eval(*args, &block)
      MrbbcEvalRecorder.record(self, args[0]) if args[0].is_a?(String) && !block
      super
    end
    alias module_eval class_eval

    def instance_eval(*args, &block)
      MrbbcEvalRecorder.record(self, args[0], 'instance_eval') if args[0].is_a?(String) && !block
      super
    end
  end
  Module.prepend(MrbbcEvalRecorder)
  at_exit { File.write(ENV.fetch('MRBBC_EVAL_UNITS_OUT'), JSON.pretty_generate(MrbbcEvalRecorder::UNITS)) }
RUBY

# [files to compile in order, the entry]: PROGRAM is a .rb file, or a sources list (.txt) whose last line is the entry
def program_sources(program)
  program = File.expand_path(program)
  return [[program], program] unless File.extname(program) == '.txt'

  files = File.readlines(program, chomp: true).reject { |l| l.strip.empty? || l.start_with?('#') }
                .map { |l| File.expand_path(l, File.dirname(program)) }
  abort "#{program}: an empty sources list" if files.empty?
  [files, files.last]
end

def discover(program, out, args)
  program = program_sources(program).last
  Dir.mktmpdir('mrbbc-eval-units') do |dir|
    hook = File.join(dir, 'hook.rb')
    File.write(hook, HOOK)
    stdout, stderr, status = Open3.capture3({ 'MRBBC_EVAL_UNITS_OUT' => out }, RbConfig.ruby, '-r', hook, program, *args)
    $stderr.write(stderr)
    abort "discover: #{program} failed (#{status.exitstatus})" unless status.success?
    stdout
  end
end

# Units a file's top level cannot hold in one literal: each block of UNIT_CHUNK assignments is a function of its own
UNIT_CHUNK = 100

def generate(units)
  out = +"# frozen_string_literal: true\n# generated by scripts/mrbbc-eval-units.rb: the sources class_eval of a String ran at build time\n"
  out << "MRBBC_EVAL_UNITS = {}\n"
  units.each_slice(UNIT_CHUNK) do |slice|
    out << "1.times do\n"
    slice.each do |u|
      singleton = u['kind'] == 'instance_eval'
      anon = u['class'].nil?
      # the runtime's key (mrbbc_eval_string): "s:" for instance_eval, the class's name or "#<anon:N>", NUL, the source
      key = "#{'s:' if singleton}#{anon ? "\#<anon:#{u['anon']}>" : u['class']}\0#{u['code']}"
      # a named class is a constant the lowering sees (its defs are the program's own); an anonymous one is the argument
      recv = anon ? 'k' : u['class']
      out << "  MRBBC_EVAL_UNITS[#{key.inspect}] = lambda { |k|\n    #{recv}.#{singleton ? 'instance_eval' : 'class_eval'} {\n" \
             "#{u['body'] || u['code']}\n    }\n  }\n"
    end
    out << "end\n"
  end
  out << "MRBBC_EVAL_UNITS.freeze\n"
end

# The units of a recorded boot's manifest: [units, {reason => count} of the strings left out]
def from_manifest(manifest)
  require_relative 'discourse-world-sources'
  require_relative 'eval_unit_scope'
  manifest = File.expand_path(manifest)
  data = JSON.parse(File.read(manifest, encoding: Encoding::UTF_8))
  base = File.dirname(manifest)
  gemroot = File.join(base, "gems/ruby/#{RbConfig::CONFIG['ruby_version']}")
  place = lambda do |path|
    return path.sub('$WORLD', data.fetch('root')).sub('$RUBY/rubylibdir', RbConfig::CONFIG['rubylibdir']) unless path.start_with?('$GEM/')

    %W[#{gemroot}/gems #{gemroot}/bundler/gems #{RbConfig::CONFIG['prefix']}/lib/ruby/gems/#{RbConfig::CONFIG['ruby_version']}/gems].map { |d| File.join(d, path.delete_prefix('$GEM/')) }.find { |f| File.file?(f) }
  end
  files, = DiscourseWorldSources.list(manifest)
  compiled = files.to_h { |f| [f, true] }
  ancestors = data.fetch('owner_ancestors').to_h { |o| [o['owner'], o['ancestors']] }.select { |name, _| name.match?(/\A[A-Z]/) }
  scope = ConstantScope.new(files.drop(1), ancestors)
  left = Hash.new(0)
  seen = {}
  skip = lambda do |reason|
    left[reason] += 1
    nil
  end
  units = data.fetch('compilations').filter_map do |c|
    next unless c['kind'] == 'eval' && c['receiver_kind'] == 'module'

    file = place.(c.fetch('caller'))
    next skip.('its caller is not in the world') unless compiled.key?(file)

    name = c.fetch('receiver')
    kind = 'class_eval'
    if (m = /\A#<Class:([A-Z][\w:]*)>\z/.match(name))
      name = m[1]
      kind = 'instance_eval'
    end
    next skip.('an anonymous class') unless name.match?(/\A[A-Z]\w*(::[A-Z]\w*)*\z/)

    code = File.read(File.join(base, c.fetch('source')), encoding: Encoding::UTF_8)
    next if seen[[kind, name, code]]

    seen[[kind, name, code]] = true
    begin
      { 'kind' => kind, 'class' => name, 'anon' => 0, 'code' => code, 'body' => scope.rewrite(code, name, file, c.fetch('line')) }
    rescue ConstantScope::Unsupported => e
      skip.(e.message)
    end
  end
  [units, left]
end

# A program that is several files concatenated, each after a `# ---- PATH` line (a closed world's sources in load order), is
# split back into those files when the runtime keeps source positions (RT_CFLAGS=-DMRBBC_SOURCE_POSITIONS=1) or SPLIT=1 is
# in the environment: they are compiled as separate files (ScriptWorldMrbbcBuild.lower_ir takes a list), so a frame of an
# uncaught error's backtrace names its own file and line. The text before the first marker is "prelude.rb". The names are the
# paths made relative (a gem's from its own directory); the compile runs in DIR, where the parts are written. Returns [names, ...]; the
# program itself when it has no marker.
MARKER = /\A# ---- (.+)\z/

def split_marked(program, dir)
  parts = []
  File.foreach(program, encoding: "UTF-8") do |line|
    if (m = MARKER.match(line.chomp.scrub)) then parts << [m[1], +'']
    else
      (parts << ['prelude.rb', +''] if parts.empty?)
      parts.last[1] << line
    end
  end
  return [program] unless parts.size > 1 && parts.any? { |name, _| name != 'prelude.rb' }

  seen = {}
  parts.map do |name, text|
    # relative, so the compile reads the part (an absolute name is the real file); a gem's path from its directory: "gems/NAME-V/lib/..."
    rel = name == 'prelude.rb' ? name : name.sub(%r{\A/+}, '').sub(%r{\A.*/gems/(?=[^/]+-\d[^/]*/)}, '')
    rel = "#{seen[rel] += 1}-#{rel}" if seen.key?(rel)
    seen[rel] ||= 0
    FileUtils.mkdir_p(File.dirname(File.join(dir, rel)))
    File.binwrite(File.join(dir, rel), text)
    rel
  end
end

# --interp: discover without CRuby, in nfcast-rb, to a fixed point (see the head of this file)
def discover_interp(program, out, args, max_rounds: 20)
  require_relative '../bc2cpp/tools/script_world/mrbbc_build'
  require_relative 'mrbbc-world-dump'
  nfcast = MrbbcWorldDump.nfcast_tool
  units = []
  files, program = program_sources(program)
  max_rounds.times do |round|
    Dir.mktmpdir('mrbbc-eval-interp') do |dir|
      unit_rb = File.join(dir, 'units.rb')
      File.write(unit_rb, generate(units))
      ir = File.join(dir, 'program.ir')
      # a round has not seen every string yet: the calls of the methods they define are looked up at run time, not refused
      ENV['MRBBC_LOWER_UNKNOWN_SENDS'] = '1'
      if files != [program]
        # a list of sources (scripts/mrbbc-gem-sources.rb's): the files are separate already, so a frame names its own file
        File.binwrite(ir, ScriptWorldMrbbcBuild.lower_ir(sources: [unit_rb, *files], dir: dir))
      else
        split = ENV['SPLIT'] == '1' || ENV.fetch('RT_CFLAGS', '').include?('MRBBC_SOURCE_POSITIONS=1')
        names = split ? split_marked(program, dir) : [program]
        # (the parts' names are relative to DIR, where the compile runs, so a backtrace names them as they are)
        sources = names == [program] ? [unit_rb, program] : ['units.rb', *names]
        File.binwrite(ir, Dir.chdir(names == [program] ? Dir.pwd : dir) { ScriptWorldMrbbcBuild.lower_ir(sources: sources, dir: dir) })
      end
      rec = File.join(dir, 'record.jsonl')
      status = nil
      Open3.popen3({ 'MRBBC_EVAL_RECORD' => rec, 'NFCAST_RB_TIER' => 'off' }, nfcast, ir, *args,
                   chdir: File.dirname(program)) do |i, o, e, t|
        i.close
        outr = Thread.new { o.read }
        errr = Thread.new { e.read }
        status = t.value
        stdout = outr.value
        stderr = errr.value
        $stderr.write("discover --interp round #{round + 1}: #{status.success? ? 'ran' : "exited #{status.exitstatus}"}, " \
                      "#{units.size} unit(s)\n")
        $stderr.write(stderr.lines.map { |l| "  | #{l}" }.join) unless status.success?
        @last_stdout = stdout
      end
      seen = File.file?(rec) ? File.readlines(rec).map { |l| JSON.parse(l) } : []
      fresh = seen.reject { |r| units.any? { |u| u.values_at('kind', 'class', 'anon', 'code') == r.values_at('kind', 'class', 'anon', 'code') } }
      fresh.each { |r| r['kind'] = 'class_eval' if r['kind'] == 'module_eval' }
      fresh = fresh.uniq { |r| r.values_at('kind', 'class', 'anon', 'code') }.reject do |r|
        units.any? { |u| u.values_at('kind', 'class', 'anon', 'code') == r.values_at('kind', 'class', 'anon', 'code') }
      end
      if fresh.empty?
        File.write(out, JSON.pretty_generate(units))
        abort "discover --interp: #{program} failed (#{status.exitstatus}) with all of its #{units.size} unit(s)" unless status.success?
        return @last_stdout
      end
      units.concat(fresh)
    end
  end
  abort "discover --interp: no fixed point after #{max_rounds} rounds (#{units.size} units)"
end

mode = ARGV.shift
output = nil
if (i = ARGV.index('-o'))
  output = ARGV[i + 1]
  ARGV.slice!(i, 2)
end
case mode
when 'discover'
  interp = !ARGV.delete('--interp').nil?
  program = ARGV.shift or abort 'usage: mrbbc-eval-units.rb discover [--interp] PROGRAM.rb|SOURCES.txt [-o UNITS.json]'
  ARGV.shift if ARGV.first == '--'
  (interp ? method(:discover_interp) : method(:discover)).call(program, output || 'units.json', ARGV)
when 'manifest'
  src = ARGV.shift or abort 'usage: mrbbc-eval-units.rb manifest MANIFEST.json [-o UNITS.json]'
  units, left = from_manifest(src)
  File.write(output || 'units.json', JSON.pretty_generate(units))
  warn "manifest: #{units.size} units", *left.map { |reason, n| "  #{n} left out: #{reason}" }
when 'generate'
  src = ARGV.shift or abort 'usage: mrbbc-eval-units.rb generate UNITS.json [-o units.rb]'
  text = generate(JSON.parse(File.read(src)))
  output ? File.write(output, text) : puts(text)
else
  abort 'usage: mrbbc-eval-units.rb discover|manifest|generate ...'
end
