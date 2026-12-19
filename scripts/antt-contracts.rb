#!/usr/bin/env ruby
# frozen_string_literal: true
# Rattle-style contracts in magic comments, for any input language (docs/notes/antt-contracts.md).
#
# A magic comment carries a marker right after the comment opener: `//@` (C, C++, Cpp2, Go, JS, Rust, Swift), `#@` (Ruby, Python,
# shell), `--@` (Haskell, Lua, SQL); a block comment is `/*@ ... */` or, in Haskell, `{-@ ... @-}`. What follows is AnTT, in
# Rattle's clauses (`requires { P }`, `ensures { Q }`, with `result` the return value), over the binders that a `fn` line names:
#
#   //@ from std.Nat use ℕ, ◌≤◌, ◌+◌
#   //@ from std.List use List
#   //@ fn clamp (lo hi x : ℕ) : ℕ
#   //@ requires { lo ≤ hi }
#   //@ ensures { lo ≤ result }
#   int clamp(int lo, int hi, int x) { ... }
#
# `invariant { P }`, inside the function body above a loop, is the invariant of the nth loop of the function (scripts/antt-ir.rb);
# it is not typed here (it speaks of the IR's slots). `proof FILE.antt` (see scripts/antt-verify.rb) names a proof module of the contracts below; it is not read here.
# `from`/`use` lines go to the top of the generated module. `fn NAME BINDERS [: RESULT]` starts a contract; its `requires` and
# `ensures` clauses (any number, any lines inside the braces) become the definitions NAME_requires_N : BINDERS → Type 0 and
# NAME_ensures_N : BINDERS → (result : RESULT) → Type 0, so `antt check` confirms that each clause is a well-typed AnTT proposition
# over the function's own parameters. The function's body is not translated: a contract is stated and typed, not verified.
#
#   ruby scripts/antt-contracts.rb --check FILE...        # generate, run antt check, report errors at the source lines
#   ruby scripts/antt-contracts.rb --out DIR FILE...      # write the AnTT project (DIR/src, DIR/antt-project.json), no check
#   options: --marker=PREFIX (line marker, overriding the file's language), --antt=PATH, --std=DIR (AnTT's lib, default build/antt/lib)
# Exit status: 0 accepted, 1 refused (a contract error or an antt error), 2 called wrongly, 3 antt is not built (--check).
Encoding.default_external = Encoding::UTF_8
Encoding.default_internal = nil
require "fileutils"
require "open3"
require "tmpdir"
require "json"

ROOT = File.expand_path("..", __dir__)
C_LIKE = { line: "//@", block: ["/*@", "*/"] }.freeze
HASH = { line: "#@", block: nil }.freeze
DASH = { line: "--@", block: ["{-@", "@-}"] }.freeze
LANGS = {
  %w[.c .h .cc .cpp .cxx .hpp .hh .cpp2 .go .js .ts .rs .swift .java .cs .m .mm .cu] => C_LIKE,
  %w[.rb .py .sh .bash .pl .r .jl] => HASH,
  %w[.hs .lhs .lua .sql .ada .elm] => DASH,
}.freeze

Directive = Struct.new(:kind, :text, :line, :lines) # lines: [[source line, text]]
Contract = Struct.new(:name, :binders, :result, :line, :requires, :ensures, :last, :uses, :invariants)

class ContractError < StandardError; end

def language_for(path, marker)
  return { line: marker, block: nil } if marker
  ext = File.extname(path).downcase
  LANGS.each { |exts, l| return l if exts.include?(ext) }
  raise ContractError, "#{path}: unknown language (no magic-comment marker for #{ext.empty? ? "no extension" : ext}); give --marker=PREFIX"
end

# The magic comment lines of a file: [source line, text after the marker].
def magic_lines(path, lang)
  out = []
  in_block = false
  File.readlines(path, chomp: true, encoding: "UTF-8").each_with_index do |raw, i|
    n = i + 1
    s = raw.strip
    if in_block
      if (k = s.index(lang[:block][1]))
        out << [n, s[0...k].sub(/\A\*\s?/, "")] unless s[0...k].strip.empty?
        in_block = false
      else
        out << [n, s.sub(/\A\*\s?/, "")]
      end
    elsif lang[:block] && s.start_with?(lang[:block][0])
      rest = s[lang[:block][0].size..]
      if (k = rest.index(lang[:block][1]))
        out << [n, rest[0...k].strip] unless rest[0...k].strip.empty?
      else
        out << [n, rest.strip] unless rest.strip.empty?
        in_block = true
      end
    elsif s.start_with?(lang[:line])
      out << [n, s[lang[:line].size..].sub(/\A /, "")]
    end
  end
  raise ContractError, "#{path}: a block magic comment is not closed" if in_block
  out
end

def depth_change(text)
  text.each_char.sum { |c| c == "{" ? 1 : c == "}" ? -1 : 0 }
end

# Split the magic lines into directives: `from`/`use` lines, `fn` headers, `requires`/`ensures` clauses (to the closing brace).
def directives(path, lines)
  out = []
  cur = nil
  depth = 0
  lines.each do |n, text|
    if cur && ![:header, :proof].include?(cur.kind) && depth > 0
      cur.lines << [n, text]
      depth += depth_change(text)
    elsif text =~ /\A(from|use)\b/
      out << (cur = Directive.new(:header, text, n, [[n, text]]))
    elsif text =~ /\Aproof\b/ # `proof FILE.antt`: a proof module for scripts/antt-verify.rb, not a clause
      out << (cur = Directive.new(:proof, text, n, [[n, text]]))
      depth = 0
    elsif text =~ /\Afn\b/
      out << (cur = Directive.new(:fn, text, n, [[n, text]]))
      depth = 0
    elsif text =~ /\A(requires|ensures|invariant)\b/
      kind = $1.to_sym
      out << (cur = Directive.new(kind, text, n, [[n, text]]))
      depth = depth_change(text)
    elsif text.strip.empty?
      next
    elsif cur && ![:header, :fn, :proof].include?(cur.kind) # a clause's text goes on
      raise ContractError, "#{path}:#{n}: text outside braces after a `#{cur.kind}` clause: #{text.strip}"
    elsif cur && cur.kind != :proof
      cur.lines << [n, text]
      cur.text += " " + text.strip
    else
      raise ContractError, "#{path}:#{n}: a magic comment must start with from, use, fn, requires, ensures, invariant or proof: #{text.strip}"
    end
    raise ContractError, "#{path}:#{n}: unbalanced `}` in a clause" if depth < 0
  end
  if cur && ![:header, :fn, :proof].include?(cur.kind) && depth != 0
    raise ContractError, "#{path}:#{cur.line}: the `{` of this #{cur.kind} clause is not closed"
  end
  out
end

# The names a telescope of `(a b : T) (c : U)` binds, and a check that it has no other shape.
def binder_names(path, line, binders)
  names = []
  rest = binders.strip
  until rest.empty?
    unless rest.start_with?("(")
      raise ContractError, "#{path}:#{line}: parameters are written `(x y : T)`, one parenthesis group each; got `#{rest[0, 20]}`"
    end
    depth = 0
    k = rest.each_char.with_index { |c, i| depth += 1 if c == "("; depth -= 1 if c == ")"; break i if depth.zero? }
    raise ContractError, "#{path}:#{line}: unbalanced parenthesis in the parameters" unless k.is_a?(Integer)
    inner = rest[1...k]
    colon = inner.index(":") or raise ContractError, "#{path}:#{line}: a parameter group needs a type: `(x : T)`"
    names.concat(inner[0...colon].split)
    rest = rest[(k + 1)..].strip
  end
  names
end

def parse_fn(path, d)
  m = d.text.match(/\Afn\s+([A-Za-z_][A-Za-z0-9_'-]*)\s*(.*)\z/m) or
    raise ContractError, "#{path}:#{d.line}: `fn` wants a name: `fn NAME (x : T) : RESULT`"
  name, rest = m[1], m[2]
  depth = 0
  colon = nil
  rest.each_char.with_index do |c, i|
    depth += 1 if c == "(" || c == "{"
    depth -= 1 if c == ")" || c == "}"
    if c == ":" && depth.zero?
      colon = i
      break
    end
  end
  binders = colon ? rest[0...colon] : rest
  result = colon ? rest[(colon + 1)..].strip : nil
  raise ContractError, "#{path}:#{d.line}: empty result type after `:`" if result && result.empty?
  binder_names(path, d.line, binders)
  Contract.new(name, binders.strip, result, d.line, [], [], d.lines.last[0], [], [])
end

def clause_term(path, d)
  first = d.lines.first[1]
  open = first.index("{") or raise ContractError, "#{path}:#{d.line}: `#{d.kind}` wants a term in braces: `#{d.kind} { P }`"
  head = first[d.kind.to_s.size...open].strip
  raise ContractError, "#{path}:#{d.line}: unexpected `#{head}` before `{` (resources are not supported)" unless head.empty?
  flat = d.lines.map { |n, t| [n, t] }
  flat[0] = [flat[0][0], first[(open + 1)..]]
  body = flat.map(&:last).join("\n")
  close = body.rindex("}") or raise ContractError, "#{path}:#{d.line}: the clause is not closed"
  unless body[(close + 1)..].strip.empty?
    raise ContractError, "#{path}:#{d.line}: text after the closing brace: #{body[(close + 1)..].strip}"
  end
  flat[-1] = [flat[-1][0], flat[-1][1][0...flat[-1][1].rindex("}")]]
  terms = flat.reject { |_, t| t.strip.empty? }
  raise ContractError, "#{path}:#{d.line}: an empty `#{d.kind}` clause" if terms.empty?
  terms
end

# One source file: its contracts, its header lines, as generated lines [text, source line].
def generate(path, marker)
  lang = language_for(path, marker)
  dirs = directives(path, magic_lines(path, lang))
  gen = []
  contracts = []
  cur = nil
  dirs.each do |d|
    case d.kind
    when :header then gen << [d.text.strip, d.line]
    when :proof then next
    when :fn
      contracts << (cur = parse_fn(path, d))
      cur.uses = gen.select { |t, _| t.size.positive? }.map(&:first)
    else
      raise ContractError, "#{path}:#{d.line}: `#{d.kind}` before any `fn` line" unless cur
      terms = clause_term(path, d)
      if d.kind == :invariant # inside the function: the nth invariant is the nth loop's, and it does not move where the contract is bound
        cur.invariants << [terms, d.line]
      else
        cur.last = [cur.last, terms.last[0]].max
        (d.kind == :requires ? cur.requires : cur.ensures) << [terms, d.line]
      end
    end
  end
  gen << ["", nil]
  contracts.each do |c|
    names = binder_names(path, c.line, c.binders).join(" ")
    pre = c.binders.empty? ? "" : "#{c.binders} → "
    c.requires.each_with_index do |(terms, line), i|
      gen << ["pub #{c.name}_requires_#{i} : #{pre}Type 0", line]
      gen << ["#{c.name}_requires_#{i} #{names} =".squeeze(" "), line]
      terms.each { |n, t| gen << ["  #{t.strip}", n] }
      gen << ["", nil]
    end
    c.ensures.each_with_index do |(terms, line), i|
      res = c.result ? "(result : #{c.result}) → " : ""
      gen << ["pub #{c.name}_ensures_#{i} : #{pre}#{res}Type 0", line]
      gen << ["#{c.name}_ensures_#{i} #{names}#{c.result ? " result" : ""} =".squeeze(" "), line]
      terms.each { |n, t| gen << ["  #{t.strip}", n] }
      gen << ["", nil]
    end
  end
  [gen, contracts]
end

def module_name(path)
  "Contract" + File.basename(path).split(/[^A-Za-z0-9]+/).reject(&:empty?).map { |w| w[0].upcase + w[1..] }.join
end

# One contract as the IR form that be/nfcxx_ir.c carries into the module (NFCXX_IR_CONTRACTS=FILE, docs/notes/antt-contracts.md):
# strings use the IR's escapes, `\\`, `\"`, `\n`, and octal `\NNN` for every other byte (UTF-8 is written byte by byte).
def ir_str(t)
  '"' + t.each_byte.map do |b|
    case b
    when 0x22 then '\\"'
    when 0x5c then "\\\\"
    when 0x0a then "\\n"
    when 0x20..0x7e then b.chr
    else format("\\%03o", b)
    end
  end.join + '"'
end

def ir_form(path, c)
  clause = ->(kind, (terms, _line)) { "(#{kind} #{ir_str(terms.map { |_, t| t.strip }.join(" "))})" }
  parts = ["(at #{ir_str(path)} #{c.last})", "(name #{ir_str(c.name)})", "(params #{ir_str(c.binders)})"]
  parts << "(result #{ir_str(c.result)})" if c.result
  parts << "(uses #{c.uses.map { |u| ir_str(u) }.join(" ")})" unless c.uses.empty?
  parts.concat(c.requires.map { |r| clause.("requires", r) })
  parts.concat(c.ensures.map { |r| clause.("ensures", r) })
  parts.concat(c.invariants.map { |r| clause.("invariant", r) })
  "(contract " + parts.join(" ") + ")"
end

marker = nil
antt = File.join(ROOT, "build/antt/bin/antt")
std = File.join(ROOT, "build/antt/lib")
out = nil
ir_out = nil
check = false
files = []
ARGV.each do |a|
  case a
  when "--check" then check = true
  when /\A--out=(.+)\z/ then out = $1
  when /\A--ir=(.+)\z/ then ir_out = $1
  when /\A--marker=(.+)\z/ then marker = $1
  when /\A--antt=(.+)\z/ then antt = $1
  when /\A--std=(.+)\z/ then std = $1
  when /\A--/ then abort "antt-contracts: unknown option #{a}"
  else files << a
  end
end
if ARGV.include?("--out")
  abort "antt-contracts: write --out=DIR"
end
if files.empty? || (!check && !out && !ir_out)
  warn "usage: antt-contracts.rb [--check | --out=DIR | --ir=FILE] [--marker=PREFIX] [--antt=PATH] [--std=DIR] FILE..."
  exit 2
end

if ir_out && !check && !out # the contracts as IR forms, one line each, for NFCXX_IR_CONTRACTS
  lines = []
  begin
    files.each do |f|
      abort "antt-contracts: #{f}: no such file" unless File.file?(f)
      generate(f, marker)[1].each { |c| lines << ir_form(f, c) }
    end
  rescue ContractError => e
    warn "antt-contracts: #{e.message}"
    exit 1
  end
  File.write(ir_out, lines.map { |l| l + "\n" }.join, encoding: "UTF-8")
  puts "antt-contracts: #{lines.size} contract(s) into #{ir_out}"
  exit 0
end

dir = out || Dir.mktmpdir("antt-contracts")
FileUtils.rm_rf(File.join(dir, "src"))
FileUtils.mkdir_p(File.join(dir, "src"))
map = {} # module file => [[source path, source line] per generated line]
mods = []
total = 0
begin
  files.each do |f|
    abort "antt-contracts: #{f}: no such file" unless File.file?(f)
    gen, contracts = generate(f, marker)
    next if contracts.empty? && gen.all? { |t, _| t.empty? }
    mod = module_name(f)
    raise ContractError, "#{f}: module #{mod} comes from another file too" if mods.include?(mod)
    mods << mod
    total += contracts.sum { |c| c.requires.size + c.ensures.size }
    header = ["-- Generated by scripts/antt-contracts.rb from #{f}: the magic comments, as AnTT.", ""]
    text = (header + gen.map(&:first)).join("\n").rstrip + "\n"
    File.write(File.join(dir, "src", "#{mod}.antt"), text, encoding: "UTF-8")
    map["src/#{mod}.antt"] = (header.map { nil } + gen.map { |_, n| n }).map { |n| n && [f, n] }
  end
rescue ContractError => e
  warn "antt-contracts: #{e.message}"
  exit 1
end
File.write(File.join(dir, "src", "Lib.antt"), mods.map { |m| "pub mod #{m}\n" }.join)
File.write(File.join(dir, "antt-project.json"), JSON.generate({ "name" => "contracts", "src" => "src", "mounts" => { "std" => File.expand_path(std), "native" => File.join(File.expand_path(std), "native") },
                                                             "native-extensions" => ["nat"] }) + "\n")
puts "antt-contracts: #{total} clause(s) from #{mods.size} file(s)#{out ? " into #{out}" : ""}"

if check
  unless File.executable?(antt)
    warn "antt-contracts: antt is not built (scripts/setup-antt.sh)"
    exit 3
  end
  env = { "ANTT_CACHE_DIR" => File.join(dir, "cache") }
  log, st = Open3.capture2e(env, antt, "check", "src", chdir: dir)
  log = log.gsub(%r{(src/Contract\w+\.antt):(\d+):(\d+)}) do
    src = map[$1] && map[$1][$2.to_i - 1]
    src ? "#{src[0]}:#{src[1]}:#{$3}" : $&
  end
  if st.success?
    puts "antt-contracts: accepted: every clause is a well-typed proposition"
  else
    warn log.lines.reject { |l| l.start_with?("antt-project.json:") }.join
    warn "antt-contracts: refused"
  end
  FileUtils.rm_rf(dir) unless out
  exit(st.success? ? 0 : 1)
end
