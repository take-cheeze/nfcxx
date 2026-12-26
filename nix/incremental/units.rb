# frozen_string_literal: true
#
# The compiles of a package as derivations of their own (nix/incremental/default.nix, docs/notes/nix-incremental.md).
#
#   units.rb cc TOOL ARG...      stands for the compiler TOOL (an absolute path). What it does is NFCXX_UNIT_MODE's:
#                                  plan   a compile is written down with the files that it reads, and gets an empty object
#                                  take   a compile whose command and files are those of a unit in NFCXX_UNITS gets that unit's object
#                                Anything else, and all of it without a mode, is TOOL's
#   units.rb pack OUT...         shares out what "plan" wrote among the directories OUT
#   units.rb build SLICE OUT     compiles the units of one such directory, in a build directory that has their files and no others
#   units.rb restore TREE OLD=NEW...   the plan's build directory, with the paths NEW for OLD
#   units.rb report              how many units were taken
#
# A unit is only ever a saving: one that cannot be planned, or does not compile on its own files, is compiled by the package's build.
require "digest"
require "fileutils"
require "json"
require "open3"

TOP = File.realpath(ENV.fetch("NIX_BUILD_TOP"))
STORE = ENV["NIX_STORE"] || "/nix/store"
STATE = "#{TOP}/.nfcxx-units"
STATE_LOG = "#{STATE}/log"

# One command line: a compile of one C or C++ source to an object, or why not
class Command
  VALUE = %w[-o -I -D -U -include -imacros -isystem -iquote -idirafter -MF -MT -MQ -x -Xassembler -Xpreprocessor -Xlinker -T -L -l -u -z].freeze
  DIRS = /\A(-I|-isystem|-iquote|-idirafter)(.*)/m
  # what reads or writes other files than the ones that are looked at here
  OTHER = /\A(@|-Wp,|-gsplit-dwarf|--coverage|-ftest-coverage|-fprofile|-fbranch-prob|-fauto-profile|-save-temps|--save-temps|-MJ|-fmodule|--module|
             -specs|-fplugin|-fdump|-Xpreprocessor|--cache|-aux-info|-fcallgraph-info|-fstack-usage|-Wa,)/x
  attr_reader :args, :out, :src, :dep, :dirs, :why

  def initialize(args)
    @args, @dirs, inputs, mf, i = args, [], [], nil, 0
    while i < args.size
      a = args[i]
      if VALUE.include?(a) then v = args[i += 1]
      elsif (m = a.match(/\A(-o|-MF|-x|-include|-I|-isystem|-iquote|-idirafter)(.+)/m)) then a, v = m[1], m[2]
      else v = nil
      end
      case a
      when "-o" then @out = v
      when "-MF" then mf = v
      when "-x" then @why ||= "-x #{v}" unless %w[c c++].include?(v)
      when "-I", "-isystem", "-iquote", "-idirafter" then @dirs << v
      when /\A[^-]/ then inputs << a
      when "-" then @why ||= "standard input"
      end
      @why ||= a if a.match?(OTHER)
      i += 1
    end
    @src = inputs[0]
    @links = !args.intersect?(%w[-c -E -S -M -MM -fsyntax-only]) && !inputs.empty?
    @compiles = args.include?("-c") && !args.intersect?(%w[-E -S -M -MM -fsyntax-only]) && !inputs.empty?
    @why ||= "#{inputs.size} sources" if inputs.size != 1
    @why ||= "no source of C or C++" unless @src.to_s.match?(/\.(c|cc|cpp|cxx|c\+\+|C|CPP)\z/)
    @why ||= "no -o" unless @out
    @dep = mf || (@out && "#{@out.sub(%r{\.[^./]*\z}, "")}.d") if args.intersect?(%w[-MD -MMD])
  end

  def links? = @links
  def compiles? = @compiles
  def unit? = @compiles && !@why
end

# What a compile depends on besides its files. (The seed, a hash of the output's path, is another one in each derivation.)
def environment
  ENV.to_h.select do |k, _|
    (k.start_with?("NIX_") && !k.match?(/\ANIX_(LDFLAGS|BUILD_|LOG_FD|ATTRS|SSL|STORE\z|REMOTE)/)) || (k.start_with?("NFCXX_") && !k.start_with?("NFCXX_UNIT")) ||
      %w[CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH SOURCE_DATE_EPOCH LANG LC_ALL].include?(k)
  end.to_h { |k, v| [k, v.gsub(/-frandom-seed=\S*/, "").split(/[ ]+/).join(" ").strip] }.sort.to_h
end

def unit_id(tool, args) = Digest::SHA256.hexdigest(JSON.generate([tool, args, Dir.pwd, environment]))

def note(kind, text)
  FileUtils.mkdir_p(STATE)
  File.open(STATE_LOG, "a") { |f| f.write("#{kind} #{text.to_s.tr("\n", " ")}\n") }
  nil
end

def write_whole(path, text)
  File.binwrite("#{path}.#{Process.pid}", text)
  File.rename("#{path}.#{Process.pid}", path)
end

# --- plan ---
class Unplanned < StandardError; end

# the files of the build directory that a compile reads, by path
class Reads
  attr_reader :files, :dirs

  def initialize(tool, command)
    @command, @files, @dirs = command, {}, [Dir.pwd, File.dirname(File.expand_path(command.out))]
    command.dirs.each { |d| dir(d) if File.directory?(d) }
    listed(tool).each { |f| add(f) }
    asked_for
    raise Unplanned, "its source is not in the build directory" unless @files.key?(File.expand_path(command.src))
  end

  private

  # The host compiler lists them, once with the macro by which a source tells nfcxx's front end from it
  def listed(tool)
    args, skip = [], false
    @command.args.each do |a|
      next skip = false if skip
      next skip = true if %w[-o -MF -MT -MQ].include?(a)
      args << a unless a.match?(/\A(-c|-MD|-MMD|-MP|-MG|-W.*|-o.+|-M[FTQ].+)\z/m)
    end
    [[], ["-D__EDG__"]].flat_map do |more|
      text, err, status = Open3.capture3(File.basename(tool) == "nfcc" ? "gcc" : "g++", *args, *more, "-M", "-MT", "x")
      raise Unplanned, "its headers cannot be listed: #{err.lines.grep(/error/).first}" unless status.success?
      text.gsub("\\\n", " ").sub(/\A\s*x:/, "").scan(/(?:\\.|\S)+/).map { |w| w.gsub(/\\([ #\\])/, '\1').gsub("$$", "$") }
    end.uniq
  end

  # a/../b needs a, too
  def dir(path)
    path = File.absolute_path?(path) ? path : "#{Dir.pwd}/#{path}"
    @dirs << path if path.start_with?("#{TOP}/")
  end

  def add(name)
    path = File.expand_path(name)
    return if path.start_with?("#{STORE}/") && !path.start_with?(*outputs)
    raise Unplanned, "it reads #{path}" unless path.start_with?("#{TOP}/") && File.file?(path)
    raise Unplanned, "#{path} is a link" unless File.realpath(path) == path   # a header's own directory is searched, and it has two
    dir(File.dirname(name))
    return if @files.key?(path)
    text = File.binread(path)
    raise Unplanned, "#{path} names an output of the package" if names_output?(text)
    raise Unplanned, "#{path} reads other files" if text.match?(/\.incbin|#\s*embed\b|__has_embed|__TIMESTAMP__/)
    @files[path] = text
  end

  # __has_include: a file that is there is a file of the unit, included or not, and one that is not there has to be missing later, too.
  # A macro that stands for it (#define HAS(x) __has_include(x)) is followed to its uses.
  def asked_for
    macros, seen = %w[__has_include __has_include_next], {}
    while (path, macro = @files.compact.keys.product(macros).find { |k| !seen[k] })
      seen[[path, macro]] = true
      next unless @files[path].b.include?(macro.b)
      @files[path].b.each_line do |line|
        line.scan(/(#\s*define\s+)?\b#{macro}\s*\(([^)\n]*)/n) do |(defines, arg)|
          next if defines
          if (name = arg[/\A\s*["<]([^">]+)[">]\s*\z/n, 1]) then probe(path, name.force_encoding("UTF-8"))
          elsif (m = line.match(/\A\s*#\s*define\s+(\w+)\s*\(\s*(\w+)\s*\)/n)) && m[2] == arg.strip then macros |= [m[1].force_encoding("UTF-8")]
          else raise Unplanned, "#{path} has #{macro}(#{arg})"
          end
        end
      end
    end
  end

  def probe(path, name)
    [File.dirname(path), *@command.dirs].each do |d|
      file = File.expand_path("#{d}/#{name}")
      next unless file.start_with?("#{TOP}/")
      File.file?(file) ? add("#{d}/#{name}") : @files[file] = nil
    end
  end
end

# The package's own paths are others in the plan than in the package, so what names one is no unit
def outputs = @outputs ||= ENV.fetch("NFCXX_UNIT_OUTPUTS", "").split
def names_output?(text) = !outputs.empty? && text.b.match?(Regexp.union(outputs.map(&:b)))

def plan(tool, command)
  begin
    raise Unplanned, command.why if command.why
    env = environment
    raise Unplanned, "its command names an output of the package" if names_output?(JSON.generate([command.args, env]))
    reads = Reads.new(tool, command)
    FileUtils.mkdir_p(["#{STATE}/units", "#{STATE}/files"])
    files = reads.files.map do |path, text|
      next [path, nil] unless text
      sha = Digest::SHA256.hexdigest(text)
      write_whole("#{STATE}/files/#{sha}", text) unless File.exist?("#{STATE}/files/#{sha}")
      [path, sha]
    end
    unit = { id: unit_id(tool, command.args), tool:, args: command.args, cwd: Dir.pwd, env:, out: File.expand_path(command.out),
             dep: command.dep && File.expand_path(command.dep), src: File.expand_path(command.src), dirs: reads.dirs.uniq.sort, files: files.sort }
    write_whole("#{STATE}/units/#{unit[:id]}", JSON.generate(unit))
  rescue Unplanned => e
    note("unplanned", "#{command.src}: #{e.message}")
  end
  return unless command.out
  FileUtils.cp(ENV.fetch("NFCXX_UNIT_EMPTY"), command.out)
  FileUtils.chmod(0o644, command.out)
  File.write(command.dep, "#{command.out.gsub(" ", "\\ ")}:\n") if command.dep
end

def pack(outs)
  units = Dir["#{STATE}/units/*"].sort.map { |f| JSON.parse(File.read(f)) }
  outs.zip(0..).each do |out, i|
    FileUtils.mkdir_p(["#{out}/units", "#{out}/files"])
    have = {}
    units.each do |u|
      next unless Digest::SHA256.hexdigest(u["src"].delete_prefix(TOP))[0, 12].hex % outs.size == i
      # a file that was generated anew between two compiles
      next note("unplanned", "#{u["src"]}: a file has changed") if u["files"].any? { |path, sha| have.fetch(path, sha) != sha }
      u["files"].each { |path, sha| have[path] = sha }
      File.write("#{out}/units/#{u["id"]}", JSON.pretty_generate(u))
    end
    have.values.compact.uniq.each { |sha| FileUtils.cp("#{STATE}/files/#{sha}", "#{out}/files/#{sha}") }
  end
  left = File.exist?(STATE_LOG) ? File.readlines(STATE_LOG).uniq : []
  puts "nfcxx units: #{units.size} planned, #{left.size} left to the package's build", left.first(20)
end

# --- build ---
# mkdir -p, but a/../b makes a
def make_dir(path)
  path.split("/").reject(&:empty?).inject("") do |at, part|
    "#{at}/#{part}".tap { |d| Dir.mkdir(d) unless File.directory?(d) }
  rescue Errno::EEXIST
    "#{at}/#{part}"
  end
end

def build(slice, out)
  units = Dir["#{slice}/units/*"].sort.map { |f| JSON.parse(File.read(f)) }
  FileUtils.mkdir_p(out)
  units.each do |u|
    (u["dirs"] + u["files"].map { |path, _| File.dirname(path) }).each { |d| make_dir(d) }
    u["files"].each { |path, sha| !sha || File.exist?(path) || FileUtils.cp("#{slice}/files/#{sha}", path) }
  end
  plain = ENV.to_h.select { |k, _| k.start_with?("NIX_", "NFCXX_") && !k.match?(/\ANIX_(BUILD_|STORE\z)/) }.transform_values { nil }
  work = Queue.new.tap { |q| units.each { |u| q << u }; q.close }
  [ENV.fetch("NIX_BUILD_CORES", "1").to_i, 1].max.times.map do
    Thread.new { while (u = work.pop) do one(u, plain, "#{out}/#{u["id"]}") end }
  end.each(&:join)
end

def one(unit, plain, dir)
  env = plain.merge(unit["env"])
  env["NIX_CFLAGS_COMPILE"] = "#{env["NIX_CFLAGS_COMPILE"]} -frandom-seed=#{unit["id"][0, 10]}"
  log = "#{STATE}.#{unit["id"]}"
  done = system(env, unit["tool"], *unit["args"], chdir: unit["cwd"], in: File::NULL, out: log, err: %i[child out])
  stem = unit["out"].sub(%r{\.[^./]*\z}, "")
  # the gcc backend's instantiation records are more than an object
  if done && File.file?(unit["out"]) && %w[ti ii].none? { |x| File.exist?("#{stem}.#{x}") } && (!unit["dep"] || File.file?(unit["dep"]))
    FileUtils.mkdir_p(dir)
    FileUtils.cp(unit["out"], "#{dir}/o")
    FileUtils.cp(unit["dep"], "#{dir}/d") if unit["dep"]
    FileUtils.cp(log, "#{dir}/log") if File.size?(log)
    File.write("#{dir}/files", JSON.generate(unit["files"]))
    puts "nfcxx unit: #{unit["src"].delete_prefix("#{TOP}/")}"
  else
    puts "nfcxx unit: #{unit["src"].delete_prefix("#{TOP}/")} is left to the package's build", File.read(log).lines.first(10)
  end
end

# --- the plan's configured tree ---
# The plan's output paths in it, all of them as long as the package's, become the package's: as Nix does for content-addressed outputs
def restore(tree, pairs)
  paths = pairs.to_h { |p| p.split("=", 2) }.reject { |old, new| old == new }
  abort "nfcxx units: an output of the plan has a name of another length" if paths.any? { |old, new| old.size != new.size }
  system("tar", "-C", TOP, "-xpf", "#{tree}/tree.tar") or abort "nfcxx units: tar failed"
  any = Regexp.union(paths.keys.map(&:b))
  changed = ->(text) { text.b.gsub(any) { |m| paths[m] || paths[m.dup.force_encoding("UTF-8")] } }
  Dir.glob("#{TOP}/**/*", File::FNM_DOTMATCH).each do |f|
    st = File.lstat(f)
    if st.symlink?
      to = File.readlink(f)
      (File.delete(f); File.symlink(changed[to], f)) if to.b.match?(any)
    elsif st.file? && (text = File.binread(f)).match?(any)
      File.chmod(st.mode | 0o200, f)
      File.binwrite(f, changed[text])
      File.chmod(st.mode, f)
      File.utime(st.atime, st.mtime, f)
    end
  end
  File.binwrite("#{TOP}/.nfcxx-vars", changed[File.binread("#{tree}/vars")])
end

# --- take ---
def take(tool, command)
  id = unit_id(tool, command.args)
  dir = ENV.fetch("NFCXX_UNITS", "").split.map { |d| "#{d}/#{id}" }.find { |d| File.file?("#{d}/o") } or return note("compiled", command.src)
  changed = JSON.parse(File.read("#{dir}/files")).find { |path, sha| (File.file?(path) ? Digest::SHA256.file(path).hexdigest : nil) != sha }
  return note("compiled", "#{command.src}: #{changed[0]} is another one") if changed
  File.delete(command.out) if File.file?(command.out)
  IO.copy_stream("#{dir}/o", command.out)
  IO.copy_stream("#{dir}/d", command.dep) if command.dep
  $stderr.write(File.binread("#{dir}/log")) if File.file?("#{dir}/log")
  note("taken", command.src)
  true
end

def cc(tool, args)
  mode = ENV["NFCXX_UNIT_MODE"].to_s
  command = Command.new(args) unless mode.empty?
  if mode == "plan" && command.compiles? then return plan(tool, command)
  elsif mode == "plan" && command.links?
    # There is nothing in the objects. A program that the build runs does nothing, and what reads the file that it should have made is not taken
    out = command.out || "a.out"
    File.delete(out) if File.exist?(out)
    return File.write(out, "#!/bin/sh\nexit 0\n", perm: 0o755)
  elsif mode == "take" && command.unit? then return if take(tool, command)
  elsif mode == "take" && command.compiles? then note("compiled", "#{command.src}: #{command.why}")
  end
  exec(tool, *args)
end

def report
  lines = File.exist?(STATE_LOG) ? File.readlines(STATE_LOG, chomp: true) : []
  taken, compiled = lines.partition { |l| l.start_with?("taken ") }
  puts "nfcxx units: #{taken.size} taken, #{compiled.size} compiled here", compiled.first(20).map { |l| "  #{l.delete_prefix("compiled ")}" }
end

case ARGV.shift
when "cc" then cc(ARGV.shift, ARGV)
when "pack" then pack(ARGV)
when "build" then build(*ARGV)
when "restore" then restore(ARGV.shift, ARGV)
when "report" then report
else abort "usage: units.rb cc|pack|build|restore|report"
end
