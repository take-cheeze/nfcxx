# The names of the methods a CRuby C extension defines (rb_define_method and its siblings, rb_define_attr, rb_define_alias),
# one a line: the lowerer's --native-methods file, so that a call of one of them in the program goes to the native method
# (README.md). The names are read from the sources as text: a name the extension computes at run time is not found, and
# its call is then NoMethodError in the lowered program.
# usage: ruby gen_names.rb SOURCE.c... > names.txt
#        ruby gen_names.rb --table [--groups] SOURCE.c... > untyped.tsv
#
# --table: the untyped natives' table (the lowerer's --untyped-natives), one row a method the sources define, with six columns:
#   owner, method, symbol (the function's C name: nfcx_shim_<symbol> is its direct entry), arity (the fixed argc, or for a
#   mruby native the count its format accepts), visibility, and params: "-" when the row has no type information, else the
#   parameter types (int64_t, double, bool), comma-separated and empty for none.
# Two kinds of row:
#   - an rb_define_method, rb_define_private_method or rb_define_protected_method (CRuby): arity-only, params "-".
#   - an mrb_define_method (mruby): a function whose body has one literal mrb_get_args(M, "FORMAT", ...) call gets its arity and
#     parameter types from the format: i -> int64_t, f -> double, b -> bool. The format's required count is the characters
#     before '|', the optional count those after it; '!' and '?' are the runtime's ignored modifiers. A specifier the typed
#     shim cannot express (o S A H n z s d), a '*' (rest), a '&' (block), ':' or any other character, and any specifier
#     after '*', make the native ineligible: no row. The registration's aspec (MRB_ARGS_REQ / OPT / ARG / REST / ANY / BLOCK)
#     is a cross-check only: a disagreement with the format is ineligible too. The row's arity is required + optional, so a
#     send is direct only with that many arguments (a send with fewer is dispatched).
# A method gets no row, so the lowerer dispatches it, when its owner is not a class the sources name, its argc is variable
# (-1, -2), its function takes a block (rb_block_given_p, rb_yield, mrb_block_given_p, mrb_yield, ...), its function is not among
# the sources, or its owner and name are also set by rb_define_alias, mrb_define_alias, rb_define_attr or by a second definition.
# A mruby native with no literal mrb_get_args call (or a dynamic format) gets no row either: its registration alone gives no
# argument information.
# --groups: also writes to stderr how many rows are arity-only, derived (typed) and how many natives are ineligible.
TABLE_BLOCK = /\b(?:rb_block_given_p|rb_yield\w*|rb_block_proc|rb_block_call|rb_need_block|mrb_block_given_p|mrb_yield\w*|mrb_block_proc|mrb_funcall_with_block\w*)\s*\(/.freeze

# The body of the function whose '{' is at OPEN in SRC (its text, braces included), or nil.
def function_body(src, open)
  depth = 0
  (open...src.length).each do |i|
    if src[i] == '{'
      depth += 1
    elsif src[i] == '}'
      depth -= 1
      return src[open..i] if depth.zero?
    end
  end
  nil
end

# The class and module names the source gives its variables: rb_define_class("N", ...) and rb_define_class_under(OUTER, "N", ...)
# (the owner's Ruby name, OUTER::N); an rb_cX or rb_mX constant is its own name. The mruby forms take the state first
# (mrb_define_class(M, "N", ...), &M or M), and a variable is its class's name the same way.
def owner_names(src)
  owners = {}
  loop do
    before = owners.size
    src.scan(/(\w+)\s*=\s*rb_define_(?:class|module)\s*\(\s*"(\w+)"/) { owners[$1] ||= $2 }
    src.scan(/(\w+)\s*=\s*rb_define_(?:class|module)_under\s*\(\s*(\w+)\s*,\s*"(\w+)"/) do |var, outer, name|
      outer_name = owners[outer] || outer[/\Arb_[cm]([A-Z]\w*)\z/, 1]
      owners[var] ||= "#{outer_name}::#{name}" if outer_name
    end
    src.scan(/(\w+)\s*=\s*mrb_define_(?:class|module)\s*\(\s*&?\w+\s*,\s*"(\w+)"/) { owners[$1] ||= $2 }
    src.scan(/(\w+)\s*=\s*mrb_define_(?:class|module)_under\s*\(\s*&?\w+\s*,\s*(\w+)\s*,\s*"(\w+)"/) do |var, outer, name|
      outer_name = owners[outer] || outer[/\Arb_[cm]([A-Z]\w*)\z/, 1]
      owners[var] ||= "#{outer_name}::#{name}" if outer_name
    end
    break if owners.size == before
  end
  owners
end

# mruby: mrb_define_method(M, owner, "name", fn, aspec) (the aspec's text is read up to the call's ')') and the other definitions
# of a name (class methods, module functions, aliases) that make a second definition of it
MRB_METHOD = /\bmrb_define_method\s*\(\s*&?\w+\s*,\s*(\w+)\s*,\s*"([^"]+)"\s*,\s*(?:MRB_METHOD_FUNC\s*\(\s*)?(\w+)\s*\)?\s*,\s*((?:[^()]|\([^()]*\))+?)\s*\)/.freeze
MRB_DEFINED = /\bmrb_define_(?:method|class_method|module_function)\s*\(\s*&?\w+\s*,\s*(\w+)\s*,\s*"([^"]+)"/.freeze
MRB_ALIAS = /\bmrb_define_alias\s*\(\s*&?\w+\s*,\s*(\w+)\s*,\s*"([^"]+)"/.freeze
# the mrb_get_args format that is one literal string (adjacent literals are not read: they are dynamic)
MRB_FORMAT = /\bmrb_get_args\s*\(\s*\w+\s*,\s*"([^"\\\n]*)"\s*[,)]/.freeze
MRB_CALLS = /\bmrb_get_args\s*\(/.freeze
# the parameter types of the specifiers the runtime's mrb_get_args takes as typed (mruby_native.h, nfcx_get_args_v)
MRB_TYPES = { 'i' => 'int64_t', 'f' => 'double', 'b' => 'bool' }.freeze
# the specifiers the runtime takes but the typed shim cannot express: a native with one is ineligible
MRB_UNTYPED = 'oSAHnzsd'.chars.freeze
# the names no direct call goes to (the closed world's own: the constructor and the reflection hooks)
MRB_EXCLUDED = %w[new method_missing respond_to_missing?].freeze

# A string literal's body with the comments out, so a mention of mrb_get_args in a comment is not a call
def without_comments(text)
  text.gsub(%r{/\*.*?\*/}m) { |c| "\n" * c.count("\n") }.gsub(%r{//[^\n]*}, '')
end

# The derivation of one format: the required and optional counts (before and after '|'), the parameter types, and why the
# native is ineligible (nil when it is not). '!' and '?' are the runtime's modifiers, which it ignores.
def derive_format(fmt)
  req = []
  opt = []
  seen_opt = false
  rest = false
  block = false
  reason = nil
  fmt.each_char do |c|
    case c
    when '|' then seen_opt = true
    when '!', '?' then nil
    when '*' then rest = true
    when '&' then block = true
    when *MRB_TYPES.keys
      reason ||= 'a specifier after *' if rest
      (seen_opt ? opt : req) << MRB_TYPES[c]
    when *MRB_UNTYPED then reason ||= "specifier #{c} is not a typed one"
    else reason ||= "specifier #{c} is not supported"
    end
  end
  reason ||= 'a rest argument (*)' if rest
  reason ||= 'a block argument (&)' if block
  { req: req.size, opt: opt.size, types: req + opt, reason: reason }
end

# The arguments an mrb_define_method aspec gives (MRB_ARGS_REQ(n) | MRB_ARGS_OPT(n) | MRB_ARGS_ARG(n, m) | MRB_ARGS_REST() |
# MRB_ARGS_ANY() | MRB_ARGS_BLOCK() | MRB_ARGS_NONE()): the counts, rest and block; nil when the text has another form.
def aspec_args(text)
  req = 0
  opt = 0
  rest = false
  block = false
  text.split('|').map(&:strip).each do |t|
    case t
    when /\AMRB_ARGS_REQ\((\d+)\)\z/ then req += Regexp.last_match(1).to_i
    when /\AMRB_ARGS_OPT\((\d+)\)\z/ then opt += Regexp.last_match(1).to_i
    when /\AMRB_ARGS_ARG\((\d+)\s*,\s*(\d+)\)\z/
      req += Regexp.last_match(1).to_i
      opt += Regexp.last_match(2).to_i
    when /\AMRB_ARGS_(?:REST|ANY)\(\)\z/ then rest = true
    when /\AMRB_ARGS_BLOCK\(\)\z/ then block = true
    when /\AMRB_ARGS_(?:NONE|NOBLOCK)\(\)\z/ then nil
    else return nil
    end
  end
  { req: req, opt: opt, rest: rest, block: block }
end

# The mruby native's row (or why it has none): [status, row_or_reason]. status is :derived, :refused or :no_row.
def mrb_native(owner, name, sym, aspec_text, body, defs)
  return [:refused, 'excluded name'] if MRB_EXCLUDED.include?(name) || name.start_with?('initialize')
  return [:refused, 'a block (yield)'] if body && body =~ TABLE_BLOCK
  return [:no_row, 'no body'] if body.nil?
  text = without_comments(body)
  calls = text.scan(MRB_CALLS).size
  return [:no_row, 'no mrb_get_args'] if calls.zero?
  return [:refused, 'more than one mrb_get_args'] if calls > 1
  fmt = text[MRB_FORMAT, 1]
  return [:no_row, 'dynamic format'] if fmt.nil?
  derived = derive_format(fmt)
  return [:refused, derived[:reason]] if derived[:reason]
  reg = aspec_args(aspec_text)
  return [:refused, 'registration aspec not read'] if reg.nil?
  if reg[:req] != derived[:req] || reg[:opt] != derived[:opt] || reg[:rest] || reg[:block]
    return [:refused, 'registration disagrees with the format']
  end
  return [:refused, 'defined twice'] if defs[[owner, name]] != 1
  [:derived, [owner, name, sym, derived[:req] + derived[:opt], 'public', derived[:types].join(',')]]
end

def table_rows(paths)
  sources = paths.map { |path| File.read(path) }
  bodies = {}
  # the bodies are found in the source with its comments out: a comment's parentheses would name the wrong function
  sources.each do |src|
    text = without_comments(src)
    text.scan(/^[^\n]*?\b(\w+)\s*\([^;{}]*\)\s*\{/) do
      bodies[$1] ||= function_body(text, Regexp.last_match.end(0) - 1)
    end
  end
  rb_rows = []
  mrb_rows = []
  defs = Hash.new(0)  # (owner, method) -> how many definitions the sources give it (rb_define_alias and rb_define_attr too)
  mrb_candidates = []
  sources.each do |src|
    owners = owner_names(src)
    owner_of = ->(var) { owners[var] || var[/\Arb_[cm]([A-Z]\w*)\z/, 1] }
    src.scan(/rb_define_alias\s*\(\s*(\w+)\s*,\s*"([^"]+)"/) { defs[[owner_of.(Regexp.last_match(1)), $2]] += 1 }
    src.scan(/rb_define_attr\s*\(\s*(\w+)\s*,\s*"([^"]+)"/) { defs[[owner_of.(Regexp.last_match(1)), $2]] += 1 }
    src.scan(/rb_define_(private_|protected_)?method\s*\(\s*(\w+)\s*,\s*"([^"]+)"\s*,\s*(?:RUBY_METHOD_FUNC\s*\(\s*)?(\w+)\s*\)?\s*,\s*(-?\d+)\s*\)/) do |vis, var, name, sym, argc|
      defs[[owner_of.(var), name]] += 1
      visibility = { 'private_' => 'private', 'protected_' => 'protected' }.fetch(vis, 'public')
      rb_rows << [owner_of.(var), name, sym, argc.to_i, visibility, '-']
    end
    src.scan(MRB_DEFINED) { defs[[owner_of.(Regexp.last_match(1)), $2]] += 1 }
    src.scan(MRB_ALIAS) { defs[[owner_of.(Regexp.last_match(1)), $2]] += 1 }
    src.scan(MRB_METHOD) do |var, name, sym, aspec_text|
      mrb_candidates << [owner_of.(var), name, sym, aspec_text]
    end
  end
  stats = Hash.new(0)
  rb_rows.select! do |owner, name, sym, argc, _visibility, _params|
    body = bodies[sym]
    owner && argc >= 0 && body && body !~ TABLE_BLOCK && defs[[owner, name]] == 1
  end
  stats[:arity_only] = rb_rows.size
  mrb_candidates.each do |owner, name, sym, aspec_text|
    status, detail = owner ? mrb_native(owner, name, sym, aspec_text, bodies[sym], defs) : [:no_row, 'owner not named']
    stats[status] += 1
    mrb_rows << detail if status == :derived
  end
  [rb_rows.map { |owner, name, sym, argc, visibility, params| [owner, name, sym, argc, visibility, params] } + mrb_rows, stats]
end

# --shims OUT_DIR TSV: the direct entries of the table's derived rows (the mruby natives with parameter types), from the table
# alone (the sources are not read):
#   nfcx_untyped_shims.h  prototypes: void nfcx_shim_<symbol>(MV *ret, MV *self, MV *a1, ...), one MV * per argument, the
#                         boxed registers the lowered code passes (emit_typed_direct)
#   nfcx_untyped_shims.cpp the extern "C" definitions: each calls its native (mrb_value <symbol>(mrb_state *, mrb_value), in
#                         the program's sources) through nfcx_native_invoke (mruby_native.h), the same frame, GC rooting and
#                         arena as a dispatched call. The native's own mrb_get_args checks the arguments as the dispatched call
#                         does: a wrong count or type raises through the frame, not in the shim.
# A row with no type information (params "-": a CRuby function, whose entry the embedder provides) gets no shim here.
TYPE_OF_PARAM = %w[int64_t double bool].freeze
if ARGV.first == '--shims'
  _, dir, tsv = ARGV
  abort 'usage: gen_names.rb --shims OUT_DIR TSV' if dir.nil? || tsv.nil?
  rows = File.readlines(tsv, encoding: 'UTF-8').reject { |l| l.start_with?('#') }.map { |l| l.chomp.split("\t", -1) }
  rows = rows.select { |r| r.size == 6 && r[5] != '-' }
  head = "/* Generated by gen_names.rb --shims from #{File.basename(tsv)}. Do not edit: rerun the generator. */\n"
  h = +head
  h << "#ifndef NFCX_UNTYPED_SHIMS_H\n#define NFCX_UNTYPED_SHIMS_H\n#include <stdint.h>\n#ifdef __cplusplus\nextern \"C\" {\n#endif\n"
  c = +"// Generated by gen_names.rb --shims from #{File.basename(tsv)}. Do not edit: rerun the generator.\n"
  c << "#include \"mruby.h\"\n#include \"mruby_native.h\"\n#include \"nfcx_untyped_shims.h\"\n"
  rows.each do |owner, method, sym, _arity, _vis, params|
    types = params.empty? ? [] : params.split(',')
    abort "gen_names --shims: #{owner}#{method}: a parameter must be int64_t, double or bool" unless types.all? { |t| TYPE_OF_PARAM.include?(t) }
    argnames = types.each_index.map { |i| "a#{i}" }
    sig = (['MV *ret', 'MV *self'] + argnames.map { |a| "MV *#{a}" }).join(', ')
    h << "void nfcx_shim_#{sym}(#{sig});\n"
    c << "extern \"C\" mrb_value #{sym}(mrb_state *M, mrb_value self);\n"
    c << "extern \"C\" void nfcx_shim_#{sym}(#{sig}) {\n"
    c << "  MV argv[#{types.size + 1}];\n  MV blk = mrb_nil_value();\n"
    c << "  argv[0] = *self;\n"
    argnames.each_with_index { |a, i| c << "  argv[#{i + 1}] = *#{a};\n" }
    c << "  (void)nfcx_native_invoke(#{sym}, NULL, ret, argv, &blk, #{types.size});\n}\n"
  end
  h << "#ifdef __cplusplus\n}\n#endif\n#endif\n"
  File.write(File.join(dir, 'nfcx_untyped_shims.h'), h)
  File.write(File.join(dir, 'nfcx_untyped_shims.cpp'), c)
  exit 0
end

if ARGV.first == '--table'
  ARGV.shift
  groups = ARGV.delete('--groups')
  rows, stats = table_rows(ARGV)
  body = +"# Generated by gen_names.rb --table from the method definitions in its sources. Do not edit: rerun the generator.\n"
  body << "# owner\tmethod\tsymbol\tarity\tvisibility\tparams\n"
  rows.each { |row| body << row.join("\t") << "\n" }
  if groups
    typed = rows.count { |r| r[5] != '-' }
    warn "gen_names: #{rows.size} rows: #{typed} with parameter types (derived from mrb_get_args), " \
         "#{rows.size - typed} arity only (no type information); #{stats[:refused]} mruby natives ineligible; " \
         "#{stats[:no_row]} mruby natives without a row (no literal mrb_get_args format)"
  end
  print body
  exit 0
end

names = []
ARGV.each do |path|
  src = File.read(path)
  src.scan(/rb_define_(?:method|private_method|protected_method|singleton_method|module_function|global_function)\s*\(\s*(?:[^,"]+,\s*)?"([^"]+)"/) { names << $1 }
  src.scan(/rb_define_attr\s*\([^,]+,\s*"([^"]+)"\s*,\s*(\w+)\s*,\s*(\w+)\s*\)/) do |name, r, w|
    names << name if r != '0'
    names << "#{name}=" if w != '0'
  end
  src.scan(/rb_define_alias\s*\([^,]+,\s*"([^"]+)"/) { names << $1 }
  # a macro over rb_define_alias (pg's SINGLETON_ALIAS(klass, "new", "old")): its name ends in ALIAS
  src.scan(/\b[A-Z_]*ALIAS\s*\(\s*\w+\s*,\s*"([^"]+)"/) { names << $1 }
  # an mruby native: its method and alias names (mrb_define_method(M, c, "name", fn, aspec), mrb_define_alias(M, c, "new", "old"))
  src.scan(/\bmrb_define_(?:method|class_method|module_function)\s*\(\s*&?\w+\s*,\s*\w+\s*,\s*"([^"]+)"/) { names << $1 }
  src.scan(/\bmrb_define_alias\s*\(\s*&?\w+\s*,\s*\w+\s*,\s*"([^"]+)"/) { names << $1 }
  # a Struct's members (rb_struct_define(name, "a", "b", NULL), rb_struct_define_under(outer, name, ...)): the layer defines
  # each reader and writer, and the Struct's own methods
  src.scan(/rb_struct_define(_under)?\s*\(([^;]*?)\bNULL\s*\)/m) do |under, args|
    # the arguments after the struct's name (and the outer module of _under) are the members
    args.split(',').drop(under ? 2 : 1).map { |a| a[/"([^"]+)"/, 1] }.compact.each { |m| names << m << "#{m}=" }
    names.concat(%w[to_a deconstruct values to_h members size length == [] []= inspect to_s])
  end
end
puts names.uniq
