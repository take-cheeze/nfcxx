#!/usr/bin/env ruby
# frozen_string_literal: true
# The IR of a C++ unit and its contracts as AnTT (docs/notes/antt-contracts.md, "From the IR to a statement"): reads the text form
# of the Path B IR (scripts/pathb-dump.rb --ir, with NFCXX_IR_CONTRACTS=FILE so that it holds the `(contract ...)` forms), and for
# each function that has a contract and lies in the subset of antt/src/Ir.antt writes
#   NAME_fn         the function as a term of `Func` (types of the parameters, the statements);
#   NAME_requires_N, NAME_ensures_N   the clauses of the contract, over the parameters;
#   NAME_spec       the statement: for all arguments in range of their types that meet the requires, if the
#                   function returns r then the ensures hold of the arguments and r (partial correctness, from the IR's semantics, within FUEL; --fuel=N).
# The parameter types come from the IR's `(params ...)`, not from the contract: the contract's binders name them, and the count
# must agree. A proof is a term of NAME_spec, written by hand against the generated module (tests/antt/contracts/ClampProof.antt).
#
#   ruby scripts/antt-ir.rb --check [--proof=FILE]... FILE.ir     # copy antt/ to a scratch project, add the module, antt check
#   ruby scripts/antt-ir.rb --out=DIR [--proof=FILE]... FILE.ir   # the same project in DIR, not checked
#   --recheck=NAME,...   after an accepted check, antt-core (the slow kernel) rechecks those definitions, with no axiom
# Exit status: 0 accepted, 1 refused (not in the subset, a bad contract, an antt error), 2 called wrongly, 3 antt is not built.
Encoding.default_external = Encoding::UTF_8
Encoding.default_internal = nil
require "fileutils"
require "open3"
require "tmpdir"
require "json"

ROOT = File.expand_path("..", __dir__)
FUEL = [100] # the fuel of a generated spec: --fuel=N

class IrError < StandardError; end

# ---- the s-expression reader: an atom is its text; a quoted string, with its prefix (`$"x"`), is [:str, decoded text, prefix] ----
def read_forms(text)
  toks = []
  i = 0
  while i < text.size
    c = text[i]
    if c == "(" || c == ")"
      toks << c
      i += 1
    elsif c =~ /\s/
      i += 1
    else
      prefix = +""
      while i < text.size && text[i] !~ /[\s()"]/
        prefix << text[i]
        i += 1
      end
      if i < text.size && text[i] == '"'
        i += 1
        raw = []
        while i < text.size && text[i] != '"'
          if text[i] == "\\"
            n = text[i + 1]
            if n == "n" then raw << 10; i += 2
            elsif n == "\\" then raw << 92; i += 2
            elsif n == '"' then raw << 34; i += 2
            elsif text[i + 1, 3] =~ /\A[0-7]{3}\z/ then raw << text[i + 1, 3].to_i(8); i += 4
            else raise IrError, "bad escape in a string"
            end
          else
            raw.concat(text[i].bytes)
            i += 1
          end
        end
        raise IrError, "unterminated string" if i >= text.size
        i += 1
        toks << [:str, raw.pack("C*").force_encoding("UTF-8"), prefix]
      else
        toks << prefix
      end
    end
  end
  parse_toks(toks)
end

def parse_toks(toks)
  stack = [[]]
  toks.each do |t|
    if t == "("
      stack << []
    elsif t == ")"
      raise IrError, "unbalanced )" if stack.size == 1
      l = stack.pop
      stack.last << l
    else
      stack.last << t
    end
  end
  raise IrError, "missing )" unless stack.size == 1
  stack[0]
end

def strv(x)
  x.is_a?(Array) && x[0] == :str ? x[1] : nil
end

# ---- the subset ----
UNSIGNED = { "bool" => 1, "unsigned_char" => 8, "unsigned_short" => 16, "unsigned_int" => 32, "unsigned_long" => 64,
             "unsigned_long_long" => 64 }.freeze

def ty(t, what)
  b = UNSIGNED[t.is_a?(String) ? t : nil]
  raise IrError, "#{what}: the type #{t.inspect} is not in the subset (unsigned integers and bool)" unless b
  "ity #{b} false"
end

class Fn
  attr_reader :name, :params, :slots
  attr_accessor :loops # the number of loops read so far: the next one's number

  def initialize(name) = (@name = name; @params = []; @slots = {}; @loops = 0)
end

def op(x, fn)
  case x
  when /\A%(\d+)\z/ then "reg #{$1}"
  when Array
    if x[0] == "const" && x.size == 3 && x[2] =~ /\A\d+\z/
      "const (#{ty(x[1], "const")}) #{x[2]}"
    else raise IrError, "operand not in the subset: #{render(x)}"
    end
  else raise IrError, "operand not in the subset: #{render(x)}"
  end
end

def slot(x, fn)
  nm = x.is_a?(Array) && x[0] == :str && x[2] == "$" ? x[1] : nil
  raise IrError, "a slot is $\"name\": #{render(x)}" unless nm && fn.slots.key?(nm)
  fn.slots[nm]
end

def render(x)
  case x
  when Array then x[0] == :str ? "#{x[2]}\"#{x[1]}\"" : "(" + x.map { |y| render(y) }.join(" ") + ")"
  else x.to_s
  end
end

BINOPS = { "wadd" => "wadd", "wsub" => "wsub", "wmul" => "wmul" }.freeze
CMPOPS = { "eq" => "eq", "ne" => "ne", "lt.u" => "ltu", "le.u" => "leu" }.freeze

def rvalue(x, fn)
  if x.is_a?(String) || (x.is_a?(Array) && x[0] == "const")
    return "opd (#{op(x, fn)})"
  end
  raise IrError, "not in the subset: #{render(x)}" unless x.is_a?(Array) && x[0].is_a?(String)
  case x[0]
  when "load"
    "load (#{ty(x[1], "load")}) #{slot(x[2], fn)}"
  when *BINOPS.keys
    "bin #{BINOPS[x[0]]} (#{ty(x[1], x[0])}) (#{op(x[2], fn)}) (#{op(x[3], fn)})"
  when *CMPOPS.keys
    "cmp #{CMPOPS[x[0]]} (#{ty(x[1], x[0])}) (#{op(x[2], fn)}) (#{op(x[3], fn)})"
  else raise IrError, "not in the subset: #{render(x)}"
  end
end

# `(block S...)` is the statements one after the other (a scope of the source, no code of its own): they are read in place.
def flatten_blocks(list)
  list.flat_map { |s| s.is_a?(Array) && s[0] == "block" ? flatten_blocks(s[1..]) : [s] }
end

def stmts(list, fn)
  items = flatten_blocks(list).reject { |s| s.is_a?(Array) && %w[loc likely unlikely].include?(s[0]) }.map { |s| stmt(s, fn) }
  items.reverse.reduce("pnil") { |rest, s| "pseq (#{s}) (#{rest})" }
end

def stmt(s, fn)
  raise IrError, "not in the subset: #{render(s)}" unless s.is_a?(Array) && s[0].is_a?(String)
  case s[0]
  when "store"
    "storeS (#{ty(s[1], "store")}) #{slot(s[2], fn)} (#{op(s[3], fn)})"
  when "let"
    raise IrError, "let: #{render(s)}" unless s[1] =~ /\A%(\d+)\z/
    "letS #{$1} (#{ty(s[2], "let")}) (#{rvalue(s[3], fn)})"
  when "set"
    raise IrError, "set: #{render(s)}" unless s[1] =~ /\A%(\d+)\z/
    "setS #{$1} (#{op(s[2], fn)})"
  when "if"
    th = s.find { |c| c.is_a?(Array) && c[0] == "then" }
    el = s.find { |c| c.is_a?(Array) && c[0] == "else" }
    raise IrError, "if without then: #{render(s)}" unless th
    "ifS (#{op(s[1], fn)}) (#{stmts(th[1..], fn)}) (#{stmts(el ? el[1..] : [], fn)})"
  when "loop"
    body = s.find { |c| c.is_a?(Array) && c[0] == "body" }
    stp = s.find { |c| c.is_a?(Array) && c[0] == "step" }
    raise IrError, "loop: #{render(s)}" unless body && stp
    id = fn.loops
    fn.loops += 1
    "loopS #{id} (#{stmts(body[1..], fn)}) (#{stmts(stp[1..], fn)})"
  when "break" then "brkS"
  when "continue" then "contS"
  when "return"
    raise IrError, "a return without a value is not in the subset" unless s.size == 2
    "retS (#{op(s[1], fn)})"
  when "trap" then "trapS"
  else raise IrError, "not in the subset: #{s[0]} (#{render(s)[0, 60]})"
  end
end

def function(form)
  name = strv(form[1]) or raise IrError, "function without a name"
  fn = Fn.new(name)
  ret = form.find { |c| c.is_a?(Array) && c[0] == "ret" }
  ps = form.find { |c| c.is_a?(Array) && c[0] == "params" }
  raise IrError, "#{name}: no (ret ...) or (params ...)" unless ret && ps
  ty(ret[1], "#{name}: the return type")
  ps[1..].each do |p|
    raise IrError, "#{name}: parameter not in the subset: #{render(p)}" unless p.is_a?(Array) && p[0] == "param" && p[1] =~ /\A%(\d+)\z/ && $1.to_i == fn.params.size
    fn.params << ty(p[3], "#{name}: parameter #{strv(p[2])}")
  end
  form.each { |c| fn.slots[strv(c[1])] = fn.slots.size if c.is_a?(Array) && c[0] == "slot" }
  body = form.reject { |c| c.is_a?(Array) && %w[ret params slot static weak].include?(c[0]) }.drop(2)
  [fn, stmts(body, fn)]
end

# ---- the contracts of an IR file ----
Contract = Struct.new(:symbol, :name, :binders, :result, :uses, :requires, :ensures, :invariants)

def contract(form)
  sym = strv(form[1]) or return nil
  get = ->(k) { form.find { |c| c.is_a?(Array) && c[0] == k } }
  name = strv(get.("name")[1])
  Contract.new(sym, name, strv(get.("params")[1]), get.("result") && strv(get.("result")[1]),
               (get.("uses") || [])[1..].to_a.map { |u| strv(u) },
               form.select { |c| c.is_a?(Array) && c[0] == "requires" }.map { |c| strv(c[1]) },
               form.select { |c| c.is_a?(Array) && c[0] == "ensures" }.map { |c| strv(c[1]) },
               form.select { |c| c.is_a?(Array) && c[0] == "invariant" }.map { |c| strv(c[1]) })
end

def binder_names(binders)
  binders.scan(/\(([^():]*):/).flat_map { |m| m[0].split }
end

def indent(t) = t.lines.map { |l| "  " + l }.join

def module_for(ir_name, fns, contracts)
  out = +"-- Generated by scripts/antt-ir.rb from the IR of #{ir_name}: the functions that have a contract, as terms of `Func`, and the\n"
  out << "-- statements of their contracts (NAME_spec), to be proved against the semantics of antt/src/Ir.antt.\n"
  out << "from Prim.Native.Nat use ℕ, zero, suc, ◌+◌, ◌*◌, ◌-◌, ◌%◌, ◌^◌, ◌≤◌, ◌<◌\n"
  out << "from std.Bool use false\nfrom std.List use List, [], ◌∷◌\nfrom std.Path use ◌≡◌, refl\nfrom std.Option use Option, none, some\nfrom nfcxx.Ir use St, updO, Ty, ity, Op, reg, const, BinOp, wadd, wsub, wmul, CmpOp, eq, ne, ltu, leu, RV, opd, load, bin, cmp, Stmt, letS, setS,\n  storeS, ifS, loopS, brkS, contS, retS, trapS, Prog, pnil, pseq, Func, run, value\n"
  uses = contracts.flat_map(&:uses).uniq.reject { |u| u =~ /\Afrom Prim\.Native\.Nat use/ }
  out << uses.join("\n") << "\n" unless uses.empty?
  contracts.each do |c|
    fn, body = fns.fetch(c.symbol)
    names = binder_names(c.binders)
    unless names.size == fn.params.size
      raise IrError, "#{c.name}: the contract has #{names.size} parameter(s), the IR function #{c.symbol} has #{fn.params.size}"
    end
    args = names.join(" ")
    out << "\n-- #{c.name} = #{c.symbol}\n"
    out << "abbrev pub #{c.name}_fn : Func\n#{c.name}_fn = record { params = #{fn.params.empty? ? "[]" : "[ " + fn.params.map { |t| "(#{t})" }.join(", ") + " ]"}; body = #{body} }\n"
    pre = c.binders.empty? ? "" : "#{c.binders} → "
    c.requires.each_with_index do |t, i|
      out << "\nabbrev pub #{c.name}_requires_#{i} : #{pre}Type 0\n#{c.name}_requires_#{i} #{args} =\n#{indent(t)}\n"
    end
    c.ensures.each_with_index do |t, i|
      res = c.result ? "(result : #{c.result}) → " : ""
      out << "\nabbrev pub #{c.name}_ensures_#{i} : #{pre}#{res}Type 0\n#{c.name}_ensures_#{i} #{args}#{c.result ? " result" : ""} =\n#{indent(t)}\n"
    end
    raise IrError, "#{c.name}: a spec needs a result type (`fn NAME (...) : T`)" unless c.result
    inrange = fn.params.each_with_index.map { |t, k| "#{names[k]} < 2 ^ #{t[/\d+/]}" }
    reqs = (0...c.requires.size).map { |i| "#{c.name}_requires_#{i} #{args}" }
    enss = (0...c.ensures.size).map { |i| "#{c.name}_ensures_#{i} #{args} r" }
    hyp = (inrange + reqs).map { |h| "(#{h})" }.join(" → ")
    hyp = hyp.empty? ? "" : hyp + " → "
    concl = enss.empty? ? "Unit {0}" : enss.map { |e| "(#{e})" }.join(" × ")

    # The invariants (`//@ invariant { P }`, the nth for the nth loop): over the names of the arguments and of the locals of the
    # function. A local that P names is a value `v` that its slot holds; a local that it does not name is a cell that may be set
    # or not; an argument is the argument, and its slot holds it reduced to its type (the loop is taken not to write it).
    unless c.invariants.empty? # none at all is a function proved by running it (SumLoopProof.antt); some must be one for each loop
      unless c.invariants.size == fn.loops
        raise IrError, "#{c.name}: the function has #{fn.loops} loop(s) and the contract #{c.invariants.size} `invariant` clause(s): one for each loop, in source order"
      end
    end
    c.invariants.each_with_index do |t, k|
      toks = t.scan(/[^\s(){}⦃⦄.;,@"«»]+/)
      slot_names = fn.slots.keys
      locals = slot_names.reject { |nm| names.include?(nm) }
      used = locals.select { |nm| toks.include?(nm) }
      cells = locals - used
      chain = slot_names.each_with_index.inject("(λ j. none)") do |acc, (nm, idx)|
        if (pi = names.index(nm))
          "(updO #{acc} #{idx} (some (#{names[pi]} % 2 ^ #{fn.params[pi][/\d+/]})))"
        elsif used.include?(nm)
          "(updO #{acc} #{idx} (some #{nm}))"
        else
          "(updO #{acc} #{idx} c_#{nm})"
        end
      end
      binds = used.map { |nm| "(#{nm} : ℕ)" } + cells.map { |nm| "(c_#{nm} : Option ℕ)" }
      out << "\n-- the invariant of loop #{k}: the slots hold the arguments and the values it names, and the clause holds\n"
      out << "abbrev pub #{c.name}_inv_#{k} : #{pre}St → Type 0\n#{c.name}_inv_#{k} #{args} st =\n"
      out << "  #{binds.map { |b| b + " × " }.join}(st.slots ≡ #{chain}) × (#{t})\n".sub("#{args}  ", "#{args} ").gsub(/ +\n/, "\n")
    end
    unless c.invariants.empty?
      out << "\n-- all the invariants of #{c.name}, by the number of the loop (none for a number that is no loop)\n"
      out << "abbrev pub #{c.name}_invs : #{pre}ℕ → St → Type 0\n"
      nest = ->(n) { n.zero? ? "zero" : "(suc " * n + "zero" + ")" * n }
      c.invariants.each_index { |k| out << "#{c.name}_invs #{args} #{nest.(k)} st = #{c.name}_inv_#{k} #{args} st\n" }
      out << "#{c.name}_invs #{args} m st = ⊥\n"
    end
    out << "\n-- If the arguments are in range of their types and meet the requires, and the function returns r within #{FUEL[0]} units of fuel\n"
    out << "-- (the depth of the run: one per statement, one per round of a loop), then the ensures hold. Partial correctness: a run that\n"
    out << "-- does not finish within the fuel is no case of it, so a proof comes with a sample run that does (the *_sample of its file).\n"
    out << "abbrev pub #{c.name}_spec : Type 0\n#{c.name}_spec =\n"
    out << "  #{c.binders.empty? ? "" : c.binders + " → "}#{hyp}(r : ℕ)\n"
    out << "    → run #{FUEL[0]} #{c.name}_fn #{names.empty? ? "[]" : "(" + names.join(" ∷ ") + " ∷ [])"} ≡ value r\n"
    out << "    → #{concl}\n"
  end
  out
end

# ---- command line ----
out_dir = nil
check = false
proofs = []
rechecks = []
files = []
antt = File.join(ROOT, "build/antt/bin/antt")
ARGV.each do |a|
  case a
  when "--check" then check = true
  when /\A--out=(.+)\z/ then out_dir = $1
  when /\A--proof=(.+)\z/ then proofs << $1
  when /\A--fuel=(\d+)\z/ then FUEL[0] = $1.to_i
  when /\A--recheck=(.+)\z/ then rechecks.concat($1.split(","))
  when /\A--antt=(.+)\z/ then antt = $1
  when /\A--/ then abort "antt-ir: unknown option #{a}"
  else files << a
  end
end
if files.size != 1 || (!check && !out_dir)
  warn "usage: antt-ir.rb [--check | --out=DIR] [--proof=FILE]... [--antt=PATH] FILE.ir"
  exit 2
end

begin
  forms = read_forms(File.read(files[0], encoding: "UTF-8"))
  mod = forms.find { |f| f.is_a?(Array) && f[0] == "ir-module" }
  ir_name = mod ? strv(mod[1]) : files[0]
  contracts = forms.select { |f| f.is_a?(Array) && f[0] == "contract" }.map { |f| contract(f) }.compact
  raise IrError, "no (contract ...) form in #{files[0]}: lower with NFCXX_IR_CONTRACTS=FILE (scripts/antt-contracts.rb --ir)" if contracts.empty?
  fns = {}
  forms.each do |f|
    next unless f.is_a?(Array) && f[0] == "function"
    sym = strv(f[1])
    next unless contracts.any? { |c| c.symbol == sym }
    fns[sym] = function(f)
  end
  contracts.each { |c| raise IrError, "#{c.name}: the IR has no function #{c.symbol}" unless fns.key?(c.symbol) }
  text = module_for(ir_name, fns, contracts)
rescue IrError => e
  warn "antt-ir: #{e.message}"
  exit 1
end

modname = "Gen" + File.basename(ir_name, ".*").split(/[^A-Za-z0-9]+/).reject(&:empty?).map { |w| w[0].upcase + w[1..] }.join
dir = out_dir || Dir.mktmpdir("antt-ir")
FileUtils.rm_rf(dir) if out_dir
FileUtils.mkdir_p(dir)
FileUtils.cp_r(File.join(ROOT, "antt/."), dir)
pj = File.join(dir, "antt-project.json")
cfg = JSON.parse(File.read(pj))
cfg["mounts"].transform_values! { |v| File.expand_path(v, File.join(ROOT, "antt")) }
File.write(pj, JSON.generate(cfg) + "\n")
File.write(File.join(dir, "src", "#{modname}.antt"), text, encoding: "UTF-8")
mods = ["pub mod #{modname}"]
proofs.each do |pf|
  nm = File.basename(pf, ".antt")
  FileUtils.cp(pf, File.join(dir, "src", "#{nm}.antt"))
  mods << "pub mod #{nm}"
end
File.open(File.join(dir, "src", "Lib.antt"), "a") { |f| f.puts mods }
puts "antt-ir: #{contracts.size} contract(s) from #{ir_name} into module #{modname}#{out_dir ? " in #{out_dir}" : ""}"
if check
  unless File.executable?(antt)
    warn "antt-ir: antt is not built (scripts/setup-antt.sh)"
    exit 3
  end
  log, st = Open3.capture2e({ "ANTT_CACHE_DIR" => File.join(dir, "cache") }, antt, "check", "src", chdir: dir)
  if st.success?
    puts "antt-ir: accepted"
    core = File.join(File.dirname(antt), "antt-core")
    rechecks.each do |name| # the slow kernel rechecks the terms that the check wrote, and shows the statement (docs/notes/antt.md)
      clog, cst = Open3.capture2e(core, "--allow-native-ext", "nat", "--show", name, File.join(dir, "cache"))
      unless cst.success? && clog.include?("axioms: none")
        warn clog.lines.last(6).join
        warn "antt-ir: antt-core did not recheck #{name} (or it rests on an axiom)"
        FileUtils.rm_rf(dir) unless out_dir
        exit 1
      end
      puts "antt-ir: antt-core rechecked #{name}: #{clog[/it rests on [^;]*; items that took an answer from native code: \d+; axioms: none/] || "axioms: none"}"
    end
  else
    warn log.lines.reject { |l| l.start_with?("antt-project.json:") }.join
    warn "antt-ir: refused"
  end
  FileUtils.rm_rf(dir) unless out_dir
  exit(st.success? ? 0 : 1)
end
