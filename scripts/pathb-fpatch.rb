#!/usr/bin/env ruby
# Prototype (docs/notes/pathb-function-patch.md): function-level rebuild of one C++ unit on Path B, x86-64 and arm64 Linux.
#   ruby scripts/pathb-fpatch.rb --state=DIR [-std=.. -I.. -D..] file.cpp -o out.o [--full]
# The first build (or --full) is pathb-cc's --ir-opt=none pipeline (front end, pathb-ssa-build, assembler) and keeps the
# front end's IR and the assembly in DIR. A later build runs the front end again, compiles only the functions whose IR
# changed, and puts their text in the kept assembly in place of the old, which is assembled into a whole object: no
# jump, no second object, no stale code. Anything it cannot prove safe is built in full (the reason is printed).
# nfcxx runs it for --patch-state=DIR. Exit status: 0 done; 1 the front end failed (it said why); 3 the tool cannot do
# this unit; 4 an option it does not take. After 3 and 4 the driver builds as it does without the tool.
require "digest"
require "fileutils"
require "rbconfig"
require_relative "nfcxx-cache"   # nfcxx_env_lines
require_relative "pathb-nothrow"

class PathbFpatch
  class Refuse < StandardError; end

  ROOT = File.expand_path("..", __dir__)
  A64 = RUBY_PLATFORM.match?(/\A(?:aarch64|arm64).*linux/)
  SSA_FLAGS = (A64 ? [] : %w[--vectorize --null-faults]).freeze   # pathb-cc's for this host
  GEN = %w[scripts/pathb-fpatch.rb scripts/pathb-ssa-build scripts/pathb-ssa.rb scripts/pathb-ssa-qbe.rb
           scripts/pathb-egraph.rb scripts/pathb-nothrow.rb build/pathb-cg/pathb-cg].freeze

  # debug: -g, a line table (pathb-cc's: the IR's (loc ...) statements, and pathb-ssa-build --debug-lines)
  # pic: -fPIC (pathb-ssa-build --pic; the front end is not told, as pathb-cc does not)
  def initialize(state, opts, src, out, debug: false, pic: false)
    @state, @opts, @src, @out, @debug, @pic = state, opts, src, out, debug, pic
    FileUtils.mkdir_p(state)
  end

  def build(full)
    File.open(file("lock"), "w") do |lock|
      lock.flock(File::LOCK_EX)
      build_locked(full)
    end
  end

  private

  def build_locked(full)
    t = clock
    new_ir = front_end
    say "front end #{since(t)}"
    reason = full ? "--full" : stale
    unless reason
      begin
        return patch(new_ir)
      rescue Refuse => e
        reason = e.message
      end
    end
    full_build(new_ir, reason)
  end

  def die(text, status = 3)
    warn "pathb-fpatch: #{text}"
    exit status
  end

  def say(text) = warn("pathb-fpatch: #{text}")
  def clock = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  def since(t) = format("%.2f s", clock - t)
  def file(name) = File.join(@state, name)

  def run(*cmd, **io)
    system(*cmd, **io) or die("#{cmd.join(' ')[0, 200]} failed (#{$?.exitstatus})")
  end

  # What the kept state was made with: the options, the source's name and the code generator.
  def stamp
    d = Digest::SHA256.new
    d << Marshal.dump([@opts, @debug, @pic, @src, Dir.pwd, nfcxx_env_lines])
    GEN.each { |f| p = File.join(ROOT, f); d << (File.file?(p) ? Digest::SHA256.file(p).hexdigest : "-") }
    d.hexdigest
  end

  def stale
    return "no earlier build" unless %w[stamp unit.ir unit.s nothrow].all? { |f| File.file?(file(f)) }

    "the options or the compiler changed" unless File.read(file("stamp")) == stamp
  end

  def front_end
    ir = file("new.ir")
    vec = file("vec")
    FileUtils.rm_f(vec)
    system({ "NFCXX_IR_VEC_HELPERS" => vec }, File.join(ROOT, "scripts", "pathb-dump.rb"), "--ir", "--ir-noinline",
           "--ir-fresh", *(@debug ? ["--ir-loc"] : []), *@opts, @src, out: ir) or exit(1)
    die("GNU vector helpers are not supported") if File.size?(vec)
    # arm64 Linux: plain char is unsigned by the ABI, unless -fsigned-char (as pathb-cc.rb renames it)
    if A64 && !@opts.include?("-fsigned-char")
      text = File.binread(ir)
      File.binwrite(ir, text.gsub(/"(?:[^"\\]|\\.)*"|(?<![\w:.$&%@])char(?!\w)/) { |m| m == "char" ? "unsigned_char" : m })
    end
    name_constants(ir)
    ir
  end

  # The front end numbers its constant data (string literals and the like) through the unit, so a new one renames all
  # that follow. They are named by their content instead, in the IR that is compiled and compared.
  def name_constants(path)
    text = File.binread(path)
    names = {}
    count = Hash.new(0)
    text.scan(/^\(data "(const(?:\.\d+)?)" (.*)$/) do |name, body|
      h = Digest::SHA256.hexdigest(body)[0, 16]
      names[name] = "const.h#{h}.#{count[h] += 1}"
    end
    return if names.empty?

    File.binwrite(path, text.gsub(/(?<=^\(data |\$|&|@)"(const(?:\.\d+)?)"/) { names[$1] ? "\"#{names[$1]}\"" : $& })
  end

  # The assembly of an IR module, and the functions its exception tables' analysis found to let no exception out.
  def codegen(ir, asm, extra = [])
    nothrow = "#{asm}.nothrow"
    FileUtils.rm_f(nothrow)
    hook = File.join(ROOT, "scripts", "pathb-fpatch-hook.rb")
    run({ "NFCXX_FPATCH_NOTHROW" => nothrow }, RbConfig.ruby, "-r", hook, File.join(ROOT, "scripts", "pathb-ssa-build"),
        *SSA_FLAGS, *(@debug ? ["--debug-lines"] : []), *(@pic ? ["--pic"] : []), *extra, "-o", asm, ir)
    File.readlines(nothrow, chomp: true)
  end

  def assemble(asm, obj)
    own = File.join(ROOT, "build", "qbe-as", "qbe-as")
    return if File.executable?(own) && system(own, "--arch=#{A64 ? "arm64" : "x86_64"}", "--format=elf", "-o", obj, asm)

    run("cc", "-c", "-x", "assembler", "-o", obj, asm)
  end

  def full_build(new_ir, reason)
    say "full build (#{reason})"
    t = clock
    FileUtils.rm_f(file("stamp"))
    nothrow = codegen(new_ir, file("unit.s"))
    assemble(file("unit.s"), @out)
    keep(new_ir, nothrow)
    say "code generation #{since(t)}"
  end

  def keep(ir, nothrow)
    File.write(file("nothrow"), nothrow.join("\n") + "\n")
    File.rename(ir, file("unit.ir"))
    File.write(file("stamp"), stamp)
  end

  # ---- the IR

  Ir = Struct.new(:head, :functions, :named, :other)

  def read_ir(path)
    forms = File.binread(path).split(/^(?=\()/)
    ir = Ir.new(forms.shift, {}, {}, [])
    forms.each do |f|
      f = f.chomp
      case f
      when /\A\(function "([^"\n]+)"/ then ir.functions[$1] = f
      when /\A\((global|data|abi-type) "([^"\n]+)"/ then ir.named["#{$1} #{$2}"] = f
      else ir.other << f
      end
    end
    ir
  end

  def sym(name) = name.gsub("$", "_x24_")
  def linkage(form) = form.scan(/^\s*\((static|weak|extern)\b([^)]*)\)/)
  # The functions and globals a form names: its own slots, which $"name" names too, are not.
  def refs(form) = form.scan(/[&$@]"([^"\n]+)"/).flatten.uniq - form.scan(/\((?:slot|param %\d+) "([^"\n]+)"/).flatten

  # ---- the assembly

  # files: the line table's source files (-g), name => number; their .file lines are taken out of the blocks and tail
  Asm = Struct.new(:blocks, :tail, :files)
  FILE_LINE = /^\.file (\d+) ("(?:[^"\\\n]|\\.)*")\n/

  # A block: [kind, names, text]; kind :function or :data. The tail is what follows the last definition.
  # (arm64: a function with a hidden result is NAME.nfcxxhid, entered through a thunk NAME in the tail; its block is NAME's)
  HIDDEN = ".nfcxxhid"
  def read_asm(path)
    text = File.binread(path)
    files = text.scan(FILE_LINE).to_h { |n, name| [name, n.to_i] }
    parts = text.gsub(FILE_LINE, "").split("\n\n", -1)
    last = parts.rindex { |p| p.end_with?("*/") && p.match?(%r{/\* end (?:function \S+|data) \*/\z}) }
    die("unexpected assembly in #{path}") unless last
    blocks = parts[0..last].map do |text|
      names = text.scan(/^"?([^\s":]+)"?:$/).flatten
      if text.match?(%r{/\* end function \S+ \*/\z})
        [:function, [names.first.delete_suffix(HIDDEN)], text]
      elsif text.end_with?("/* end data */")
        [:data, names, text]
      else
        die("unexpected block in #{path}: #{text[0, 80].inspect}")
      end
    end
    Asm.new(blocks, parts[(last + 1)..].join("\n\n"), files)
  end

  # ---- the patch

  def patch(new_path)
    t = clock
    old = read_ir(file("unit.ir"))
    new = read_ir(new_path)
    base = read_asm(file("unit.s"))
    nothrow = File.readlines(file("nothrow"), chomp: true).to_h { |n| [n, true] }

    refuse("the module's layout changed") unless old.head == new.head && old.other == new.other
    old.named.each do |key, text|
      refuse("#{key} changed") if new.named.key?(key) && new.named[key] != text
    end
    (old.functions.keys - new.functions.keys).each do |n|
      refuse("external function removed: #{n}") unless old.functions[n].match?(/\((?:static|weak)\)/)
    end

    # (the kept assembly has the linkage it was made with: a .weak mark would stay on a function that lost it)
    new.functions.each do |n, f|
      next unless old.functions[n] && old.functions[n] != f

      refuse("linkage of #{n} changed") unless linkage(old.functions[n]) == linkage(f)
    end

    defined = {}
    base.blocks.each { |_, names, _| names.each { |n| defined[n] = true } }
    changed = new.functions.keys.reject { |n| old.functions[n] == new.functions[n] }
    # (what the full build left out as unused, and the changed code now uses, is compiled with it)
    globals = new.named.keys.grep(/\A(?:global|data) /).to_h { |k| [k.split(" ", 2).last, new.named[k]] }
    moved = relocate(base, old, new, changed)
    changed -= moved
    # (not a static or weak one that the kept code left out as unused, unless what is compiled now uses it: found below)
    work = changed.select { |n| defined[sym(n)] || !new.functions[n].match?(/\((?:static|weak)\)/) }
    set = work.to_h { |n| [n, true] }
    seen = {}
    needed = {}   # the globals among them
    until work.empty?
      n = work.pop
      refs(new.functions[n] || globals[n]).each do |r|
        next if seen[r] || set[r] || defined[sym(r)]

        seen[r] = true
        if new.functions.key?(r)
          set[r] = true
          work << r
        elsif globals.key?(r)
          needed[sym(r)] = true
          work << r
        end
      end
    end
    say "#{moved.size} moved: line numbers rewritten" unless moved.empty?
    if set.empty?
      say "no function changed (#{since(t)})"
      unless moved.empty?
        File.binwrite(file("spliced.s"), text_of(base.files, base.blocks.map(&:last), base.tail))
        replace_unit
      end
      assemble(file("unit.s"), @out)
      return keep(new_path, nothrow.keys)
    end
    set.each_key do |n|
      f = new.functions[n]
      attr = f[/^\s*\((asm|section|constructor|destructor|alias|hidden-result)\b/, 1] || (f.include?("(asm ") && "asm")
      refuse("#{n}: #{attr}") if attr
    end

    mini = file("patch.ir")
    File.binwrite(mini, new.head + new.other.map { |f| f + "\n" }.join +
                        new.named.values.map { |f| f + "\n" }.join + set.keys.map { |n| new.functions[n] + "\n" }.join)
    say "#{changed.size} changed, #{set.size} to compile of #{new.functions.size} (diff #{since(t)})"
    t = clock
    found = codegen(mini, file("patch.s"), ["--no-prune"])
    say "code generation #{since(t)}"
    check_nothrow(set.keys, new, nothrow, found.to_h { |n| [n, true] })

    t = clock
    out = splice(base, read_asm(file("patch.s")), set.keys, globals, needed, defined)
    File.binwrite(file("spliced.s"), out)
    assemble(file("spliced.s"), @out)
    replace_unit
    keep(new_path, (nothrow.keys + found).uniq)
    say "splice and assemble #{since(t)}"
  end

  def refuse(why) = raise(Refuse, why)

  # (the kept state is invalid from here until keep has written the stamp again)
  def replace_unit
    FileUtils.rm_f(file("stamp"))
    File.rename(file("spliced.s"), file("unit.s"))
  end

  LOC = /\(loc ("(?:[^"\\\n]|\\.)*") (\d+)\)/

  # -g: the functions of CHANGED that differ in line numbers only. Their .loc lines in BASE are rewritten, so they are not
  # compiled again. One that has a .loc the IR's lines do not explain stays in CHANGED.
  def relocate(base, old, new, changed)
    return [] unless @debug

    names = base.files.invert
    blocks = base.blocks.select { |b| b[0] == :function }.to_h { |b| [b[1].first, b] }
    changed.select do |n|
      from = old.functions[n]
      to = new.functions[n]
      block = blocks[sym(n)]
      next false unless from && block && from.gsub(LOC) { "(loc #{$1})" } == to.gsub(LOC) { "(loc #{$1})" }

      map = {}
      ok = from.scan(LOC).zip(to.scan(LOC)).all? { |(f, a), (_, b)| (map[[f, a.to_i]] ||= b.to_i) == b.to_i }
      text = block[2].gsub(/^(\t\.loc (\d+) )(\d+)$/) do
        line = map[[names[$2.to_i], $3.to_i]]
        ok &&= !line.nil?
        "#{$1}#{line}"
      end
      block[2] = text if ok && block[2].scan(/^\t\.loc /).size == block[2].scan(/^\t\.loc \d+ \d+$/).size
      block[2].equal?(text)
    end
  end

  def text_of(files, blocks, tail)
    head = files.map { |name, n| ".file #{n} #{name}\n" }.join
    "#{head}#{blocks.join("\n\n")}\n\n#{tail}"
  end

  # The kept code has no unwind entries around calls of the functions in NOTHROW. A changed one of them must still let no
  # exception out: noexcept, or calling only functions that do not (the others that changed are checked the same way).
  def check_nothrow(names, ir, nothrow, found)
    names.each do |n|
      next unless nothrow[sym(n)]

      f = ir.functions[n]
      next if f.include?("(eh-noexcept)")

      calls = f.scan(/\(call /).size
      callees = f.scan(/\(call (?:\([^&\n]*\)|[^\s()]+) &"([^"\n]+)"/).flatten
      ok = !f.include?("(eh-spec") && calls == callees.size &&
           callees.all? { |c| nothrow[sym(c)] || found[sym(c)] || PathbNothrow.extern?(c) }
      refuse("#{n} may now throw, and the kept code assumes it cannot") unless ok
    end
  end

  # BASE with the functions NAMES taken from PATCH, and what they bring: literals (renamed, as both number their own),
  # constants, weak marks and the sections of the unwinder.
  def splice(base, patch, names, globals, needed, defined)
    tag = "p#{Digest::SHA256.hexdigest(patch.blocks.map(&:last).join)[0, 10]}"
    rename = {}
    patch.blocks.each do |kind, labels, _|
      next unless kind == :data

      labels.each { |l| rename[l] = "#{l}.#{tag}" unless globals.key?(l.gsub("_x24_", "$")) }
    end
    literal = rename.empty? ? nil : /(?<![\w.$"])(?:#{rename.keys.sort_by { |k| -k.size }.map { |k| Regexp.escape(k) }.join("|")})(?![\w.$])/
    # the patch numbers its source files on its own: .loc takes the kept assembly's number, a new file gets the next
    files = base.files.dup
    number = patch.files.to_h { |name, n| [n, files[name] ||= files.values.max.to_i + 1] }
    fix = lambda do |text|
      text = text.gsub(/^(\t\.loc )(\d+)(?= )/) { "#{$1}#{number.fetch($2.to_i) { refuse("a .loc with no .file") }}" }
      text = text.gsub(/(?<![\w$.])\.L[A-Za-z_]+[\w]*/) { "#{$&}_#{tag}" }
      literal ? text.gsub(literal) { rename[$&] } : text
    end

    want = names.to_h { |n| [sym(n), true] }
    text = {}
    hidden = {}
    data = []
    helpers = []
    patch.blocks.each do |kind, labels, block|
      if kind == :function
        # (not one of the module's: a helper of the code generator's, such as a volatile store)
        unless want[labels.first]
          helpers << block unless defined[labels.first]
          next
        end

        # (a string in the text of a function would be renamed with the labels)
        refuse("#{labels.first}: strings in its assembly") if block.match?(/\.(?:ascii|asciz|string)\b/)
        refuse("#{labels.first}: a section of its own") unless block.start_with?(".text\n")
        text[labels.first] = fix.call(block)
        hidden[labels.first] = hidden_entry?(labels.first, block)
      elsif labels.any? { |l| rename[l] }
        data << fix.call(block)
      elsif labels.any? { |l| needed[l] } && labels.none? { |l| defined[l] }
        data << block   # a global that the full build left out as unused
      end
    end
    missing = want.keys - text.keys
    refuse("not emitted: #{missing.first}") unless missing.empty?

    blocks = base.blocks.map do |kind, labels, block|
      next block unless kind == :function && text.key?(labels.first)

      # (the thunk is in the kept tail: it would be left over, or be missing)
      refuse("#{labels.first}: its hidden result changed") unless hidden_entry?(labels.first, block) == hidden[labels.first]
      text.delete(labels.first)
    end
    blocks.concat(data).concat(helpers).concat(text.values)
    body = blocks.join("\n\n")
    text_of(files, blocks, merge_tail(body, base.tail, fix.call(patch.tail)))
  end

  def hidden_entry?(name, block) = block.match?(/^"?#{Regexp.escape(name + HIDDEN)}"?:$/)

  # The tail of the kept assembly, with what only the patch's tail has: constants, weak marks, DW.ref cells.
  def merge_tail(body, base, patch)
    add = +""
    patch.scan(/^\.weak (\S+)$/) do |name,|
      add << ".weak #{name}\n" if !base.include?(".weak #{name}\n") && body.include?("\n#{name}:\n")
    end
    floats = patch[%r{^/\* floating point constants \*/\n(?:\.section .*\n|\.p2align .*\n|\S+:\n|\t\.(?:quad|int) .*\n)+}]
    add << floats if floats
    patch.scan(/^\t\.hidden (DW\.ref\.\S+)\n(?:\t.*\n|DW\.ref\.\S+:\n)+?\t\.quad .*\n/) do
      add << Regexp.last_match(0) << "\t.text\n" unless base.include?("\n#{Regexp.last_match(1)}:\n")
    end
    patch.scan(/^([A-Za-z_][\w$]*):$/) do |name,|
      refuse("a helper the kept assembly does not have: #{name}") unless name.start_with?("DW.ref.") || base.include?("\n#{name}:\n")
    end
    # before the helpers and the stack note, in a section of their own
    "#{add}\t.text\n#{base}"
  end
end

if $PROGRAM_NAME == __FILE__
  state = out = src = nil
  full = debug = pic = false
  opts = []
  args = ARGV.dup
  # the front end's options (what nfcxx passes for a plain compile); of the code generator's only -g and --pic (--avx2 is not)
  until args.empty?
    case (a = args.shift)
    when /\A--state=/ then state = a.delete_prefix("--state=")
    when "-o" then out = args.shift
    when "--full" then full = true
    when "-g", /\A-g[1-3]\z/, "-ggdb", /\A-ggdb[1-3]\z/ then debug = true
    when "-g0", "-ggdb0" then debug = false
    when "--pic" then pic = true
    when "-I", "-D", "-U" then opts << "#{a}#{args.shift}"
    when "-include", "-isystem", "-idirafter" then opts.push(a, args.shift.to_s)
    when /\A-[IDU]./, /\A-std=/, /\A-isystem./, /\A-idirafter./, /\A--diag_/, "-w", "--no_rtti", "--no_exceptions", "--short_enums",
         "--unsigned_bit_fields", "--no_char8_t", "--char8_t", "-funsigned-char", "-fsigned-char" then opts << a
    when /\A-/
      warn "pathb-fpatch: unsupported option #{a}"
      exit 4
    else src = a
    end
  end
  abort("usage: pathb-fpatch.rb --state=DIR [-std= -I -D -U] file.cpp -o out.o [--full]") unless state && src && out
  unless RUBY_PLATFORM.match?(/x86_64.*linux/) || PathbFpatch::A64
    warn "pathb-fpatch: x86-64 and arm64 Linux only"
    exit 3
  end
  begin
    PathbFpatch.new(state, opts, src, out, debug: debug, pic: pic).build(full)
  rescue StandardError => e
    warn "pathb-fpatch: #{e.class}: #{e.message}"
    exit 3
  end
end
