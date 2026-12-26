# gen_kernel.rb: port of tests/ast/fuzz/gen_kernel.py for mruby (run by tests/ast/fuzz_tier.sh through scripts/mrb.rb).
# Random numeric kernels for differential testing of the tier (tests/ast/fuzz_tier.sh).
#
# usage: scripts/mrb.rb tests/ast/fuzz/gen_kernel.rb SEED [FUNCTIONS [SEGMENTS]]
#
# Prints a Lua program: FUNCTIONS (default 10) well-typed functions over integers, floats, booleans and "numbers" (variables,
# parameters and results that are an integer in one place and a float in another; type n below) (arithmetic, bitwise
# operators, comparisons, locals, if / while / repeat / numeric for / break / return, calls of earlier functions, some of them
# recursive), each called with a number of argument tuples, some of the wrong type, through pcall; the results and the error
# messages are printed. The tier compiles these functions, so the output has to be the same as a real Lua's.
# The draws come from Rng (mruby-random's Random seeded by SEED), not from Python's random module, so the program for a given seed is not
# the Python original's; the grammar and the order of the draws are the same. With no SEGMENTS argument the count of segments
# is drawn, as in the original.
# FUZZ_MATH=1 in the environment adds calls of the math library functions the tier runs as operations (floor, ceil, min, max, abs,
# fmod, tointeger, sqrt, sin, cos, exp, log, atan), through upvalues of the chunk and as fields of `math`. It is off by default so
# that a seed gives the program it always gave (the calls take draws).
# FUZZ_TABLES=1 adds, after everything else, functions whose loops append to tables and store into them (`t[#t + 1] = v`, a store
# at a key inside the array part, stores and nils at keys of the hash part), read elements in conditions and into sums, and take
# lengths: the machine-code tier makes those stores through the interpreter's own routine, with a safe point at the loop edges.
# Off by default, and drawn last, so that a seed gives the program it always gave.
# FUZZ_CTORS=1 adds, after those, functions whose loops make tables (constructors with positional and keyed items, in locals of
# the loop, in a local of the function, and as elements of an array), read and write their elements and fields, and read records
# out of an array into a local: the machine-code tier makes the tables through the interpreter's constructor and keeps each in a
# frame slot (docs/notes/ast.md, "Tables made in the loop", "Fields"). Off by default, and drawn after the tables.
#
# FUZZ_STORES=1 adds, after those, functions that store into tables they are given, with the lengths kept in locals as well
# as taken with `#t`: appends, stores inside the array part and at keys of the hash part, updates in place,
# reads that fail where nothing was stored, two parameters that are one table, the lengths of tables without holes. The tables are
# printed after every call. FUZZ_STORES=2 also takes the lengths of tables with holes, where Lua leaves the border open: its programs
# are for a comparison with the engine without the tier, not with another Lua.

# Seeded draws: mruby-random's Random, seeded by SEED. The helpers keep the names the generator calls.
class Rng
  def initialize(seed)
    @r = Random.new(seed)
  end

  def random
    @r.rand
  end

  def randint(a, b)
    @r.rand(a..b)
  end

  def choice(seq)
    seq[@r.rand(seq.size)]
  end

  # two distinct elements of SEQ: one, then one of the others
  def sample2(seq)
    i = @r.rand(seq.size)
    a = seq[i]
    rest = seq[0, i] + seq[i + 1..-1]
    j = @r.rand(seq.size - 1)
    [a, rest[j]]
  end
end

SEED = ARGV.size > 0 ? ARGV[0].to_i : 1
NFUNCS = ARGV.size > 1 ? ARGV[1].to_i : 10
RND = Rng.new(SEED)

INT_LITS = ['0', '1', '-1', '2', '3', '5', '7', '10', '16', '63', '64', '100', '255', '65535', '2147483647', '4294967296',
            '9223372036854775807', '(-9223372036854775807 - 1)', '(1 << 62)', '9007199254740993', '-7', '-100']
FLT_LITS = ['0.0', '1.0', '0.5', '-2.5', '3.14159', '1e10', '-1e-5', '2.0', '100.25', '9007199254740992.0', '1e15', '(1e308 * 10)',
            '(-1e308 * 10)', '0.1', '-0.0']

class Func
  attr_accessor :name, :params, :ret, :level, :self_ok

  def initialize(name, params, ret, level)
    @name = name
    @params = params  # list of [name, type]
    @ret = ret
    @level = level  # a function calls only functions of a lower level, so the cost of a call is bounded
    @self_ok = false
  end
end

CUR_LEVEL = [0]
ALLOW_N = [true]
BUDGET = [0]       # calls of other functions this function may still contain (the cost of a call is bounded this way)
SELF_BUDGET = [0]  # and of itself

FUNCS = []  # callable earlier functions
TMP_COUNTER = [0]

def fresh(prefix)
  TMP_COUNTER[0] += 1
  format("%s%d", prefix, TMP_COUNTER[0])
end

def lit(t)
  t = RND.choice(['i', 'f']) if t == 'n'
  return RND.choice(INT_LITS) if t == 'i'
  return RND.choice(FLT_LITS) if t == 'f'
  RND.choice(['true', 'false'])
end

# numeric and boolean upvalues of the chunk and globals: free variables of the kernels, changed between the calls
UPS = [['u1', 'i'], ['u2', 'f'], ['u3', 'b'], ['g1', 'i'], ['g2', 'f']]

def count_of_type(env, t)
  n = 0
  env.each { |_, tt| n += 1 if tt == t }
  n
end

def vars_of(env, t)
  r = []
  env.each { |v, vt| r << v if vt == t }
  UPS.each { |v, vt| r << v if vt == t }
  if ['i', 'f'].include?(t) && ALLOW_N[0] && RND.random < 0.35
    env.each { |v, vt| r << v if vt == 'n' }  # a number of either kind where one of a given kind is wanted
  end
  r
end

MATH = ENV['FUZZ_MATH'] == '1'

# A math function by its name: an upvalue of the chunk (`mfloor`), or the field (`math.floor`).
def mname(n)
  RND.random < 0.3 ? 'math.' + n : 'm' + n
end

# A call of a math library function whose result is of type T (i or f) when its arguments are what the grammar says; a float beyond
# the integers in floor, ceil and tointeger gives a float or nil instead, which the compiled code must leave to the interpreter.
def math_expr(env, t, depth, self_fn)
  g = lambda { |tt| gen_expr(env, tt, depth - 1, self_fn) }
  k = RND.random
  if t == 'i'
    return format('%s(%s)', mname(RND.choice(['floor', 'ceil'])), g.call('f')) if k < 0.25
    return format('%s(%s * 0.25)', mname(RND.choice(['floor', 'ceil'])), g.call('i')) if k < 0.35
    return format('%s(%s, %s)', mname(RND.choice(['min', 'max'])), g.call('i'), g.call('i')) if k < 0.55
    return format('%s(%s, %s, %s)', mname(RND.choice(['min', 'max'])), g.call('i'), g.call('i'), g.call('i')) if k < 0.65
    return format('%s(%s)', mname('abs'), g.call('i')) if k < 0.75
    if k < 0.9
      d = RND.random < 0.6 ? RND.choice(['3', '7', '-2', '1', '-1']) : g.call('i')
      return format('%s(%s, %s)', mname('fmod'), g.call('i'), d)
    end
    return format('%s(%s)', mname('tointeger'), g.call('i'))
  end
  return format('%s(%s, %s)', mname(RND.choice(['min', 'max'])), g.call('f'), g.call('f')) if k < 0.2
  return format('%s(%s, %s)', mname(RND.choice(['min', 'max'])), g.call('i'), g.call('f')) if k < 0.28
  return format('%s(%s)', mname('abs'), g.call('f')) if k < 0.36
  return format('%s(%s, %s)', mname('fmod'), g.call(RND.choice(['f', 'i'])), g.call('f')) if k < 0.48
  return format('%s(%s)', mname('sqrt'), g.call(RND.choice(['f', 'i']))) if k < 0.58
  return format('%s(%s, %s)', mname('atan'), g.call('f'), g.call(RND.choice(['f', 'i']))) if k < 0.66
  format('%s(%s)', mname(RND.choice(['sin', 'cos', 'exp', 'log', 'atan'])), g.call(RND.choice(['f', 'f', 'i'])))
end

def gen_expr(env, t, depth, self_fn = nil)
  # An expression of static type T (i, f, b, or n: an integer or a float, as it falls).
  if t == 'n'
    t = RND.choice(['i', 'f', 'f'])
    if depth > 1 && RND.random < 0.3
      vs = vars_of(env, 'n')
      return RND.choice(vs) unless vs.empty?
    end
  end
  return math_expr(env, t, depth, self_fn) if MATH && t != 'b' && depth > 0 && RND.random < 0.22
  leaf = depth <= 0 || RND.random < 0.18
  if t == 'b'
    if leaf
      vs = vars_of(env, 'b')
      return RND.choice(vs) if !vs.empty? && RND.random < 0.6
      return lit('b') if RND.random < 0.5
    end
    k = RND.random
    if k < 0.45
      lt = RND.choice(['i', 'f'])
      rt = RND.choice(['i', 'f'])
      op = RND.choice(['<', '<=', '>', '>=', '==', '~='])
      return format('(%s %s %s)', gen_expr(env, lt, depth - 1, self_fn), op, gen_expr(env, rt, depth - 1, self_fn))
    end
    if k < 0.6
      return format('(not %s)', gen_expr(env, 'b', depth - 1, self_fn))
    end
    if k < 0.8
      return format('(%s %s %s)', gen_expr(env, 'b', depth - 1, self_fn), RND.choice(['and', 'or']), gen_expr(env, 'b', depth - 1, self_fn))
    end
    if k < 0.9
      return format('(%s == %s)', gen_expr(env, 'b', depth - 1, self_fn), gen_expr(env, 'b', depth - 1, self_fn))
    end
    return call_expr(env, 'b', depth, self_fn) || lit('b')
  end
  if leaf
    vs = vars_of(env, t)
    return RND.choice(vs) if !vs.empty? && RND.random < 0.65
    return lit(t)
  end
  k = RND.random
  if t == 'i'
    if k < 0.30
      op = RND.choice(['+', '-', '*'])
      return format('(%s %s %s)', gen_expr(env, 'i', depth - 1, self_fn), op, gen_expr(env, 'i', depth - 1, self_fn))
    end
    if k < 0.42
      op = RND.choice(['//', '%'])
      d = gen_expr(env, 'i', depth - 1, self_fn)
      d = RND.choice(['3', '7', '-2', '10', '1', '-1']) if RND.random < 0.5
      return format('(%s %s %s)', gen_expr(env, 'i', depth - 1, self_fn), op, d)
    end
    if k < 0.60
      op = RND.choice(['&', '|', '~', '<<', '>>'])
      r = gen_expr(env, 'i', depth - 1, self_fn)
      if (op == '<<' || op == '>>') && RND.random < 0.6
        r = RND.choice(['0', '1', '3', '31', '32', '63', '64', '65', '-1', '-64'])
      end
      return format('(%s %s %s)', gen_expr(env, 'i', depth - 1, self_fn), op, r)
    end
    return format('(- %s)', gen_expr(env, 'i', depth - 1, self_fn)) if k < 0.68
    return format('(~ %s)', gen_expr(env, 'i', depth - 1, self_fn)) if k < 0.74
    c = call_expr(env, 'i', depth, self_fn)
    return c || lit('i')
  end
  # float
  if k < 0.30
    op = RND.choice(['+', '-', '*'])
    a, b = RND.choice([['f', 'f'], ['f', 'i'], ['i', 'f']])
    return format('(%s %s %s)', gen_expr(env, a, depth - 1, self_fn), op, gen_expr(env, b, depth - 1, self_fn))
  end
  if k < 0.45
    a, b = RND.choice([['f', 'f'], ['i', 'i'], ['f', 'i'], ['i', 'f']])
    return format('(%s / %s)', gen_expr(env, a, depth - 1, self_fn), gen_expr(env, b, depth - 1, self_fn))
  end
  if k < 0.55
    a, b = RND.choice([['f', 'f'], ['f', 'i'], ['i', 'f']])
    return format('(%s %s %s)', gen_expr(env, a, depth - 1, self_fn), RND.choice(['//', '%']), gen_expr(env, b, depth - 1, self_fn))
  end
  if k < 0.62
    a = RND.choice(['f', 'i'])
    return format('(%s ^ %s)', gen_expr(env, a, depth - 1, self_fn), RND.choice(['2', '0.5', '3', '-1', '2.0', gen_expr(env, 'f', depth - 1, self_fn)]))
  end
  return format('(- %s)', gen_expr(env, 'f', depth - 1, self_fn)) if k < 0.68
  c = call_expr(env, 'f', depth, self_fn)
  c || lit('f')
end

def call_expr(env, t, depth, self_fn)
  cands = []
  if BUDGET[0] > 0
    FUNCS.each do |f|
      ok = f.ret == t || (f.ret == 'n' && ['i', 'f'].include?(t) && RND.random < 0.5)
      cands << f if ok && f.level < CUR_LEVEL[0]
    end
  end
  if self_fn && (self_fn.ret == t || (self_fn.ret == 'n' && ['i', 'f'].include?(t))) && self_fn.self_ok && SELF_BUDGET[0] > 0
    cands << self_fn
  end
  return nil if cands.empty?
  f = RND.choice(cands)
  if f.equal?(self_fn)
    SELF_BUDGET[0] -= 1
  else
    BUDGET[0] -= 1
  end
  args = []
  f.params.each do |pname, pt|
    if f.equal?(self_fn) && pt == 'i' && pname == 'd'
      args << '(d - 1)'
    elsif pt == 'i' && pname == 'd'
      args << RND.choice(['0', '1', '2'])  # the depth of a recursive function: small, or the calls would never end
    else
      args << gen_expr(env, pt, depth - 1, self_fn)
    end
  end
  format('%s(%s)', f.name, args.join(', '))
end

# the names that are not assigned: loop counters and the depth of a recursive function
def protected_name?(v)
  return true if v == 'd'
  return false unless v.start_with?('c') && v.size > 1
  digits = v[1..-1]
  digits.each_char { |c| return false unless c >= '0' && c <= '9' }
  true
end

def self_tail_call(f, env)
  # `return f(d - 1, ...)`: the depth goes down, the other arguments are whatever the function takes
  args = []
  f.params.each do |pname, pt|
    if pt == 'i' && pname == 'd'
      args << '(d - 1)'
    else
      args << gen_expr(env, pt, 2, f)
    end
  end
  format('%s(%s)', f.name, args.join(', '))
end

def void_call(env, pad, out)
  cands = FUNCS.select { |f| f.ret == 'v' && f.level < CUR_LEVEL[0] }
  return false if cands.empty? || BUDGET[0] <= 0
  BUDGET[0] -= 1
  f = RND.choice(cands)
  out << format('%s%s(%s)', pad, f.name, f.params.map { |_, pt| gen_expr(env, pt, 2, nil) }.join(', '))
  true
end

def gen_block(env, ret, depth, indent, in_loop, self_fn, nstmts)
  # Statements; the returned text may end in a return. ENV is extended by the declarations (a copy is used by inner blocks).
  out = []
  pad = '  ' * indent
  nstmts.times do
    k = RND.random
    if k < 0.26
      t = RND.choice(['i', 'i', 'f', 'f', 'b', 'n', 'n'])
      n = fresh('l')
      if t == 'n'
        out << format('%slocal %s = %s', pad, n, gen_expr(env, 'i', 3, self_fn))  # starts as an integer; assigned floats later
      else
        out << format('%slocal %s = %s', pad, n, gen_expr(env, t, 3, self_fn))
      end
      env[n] = t
    elsif k < 0.46
      if RND.random < 0.15  # an assignment to an upvalue of the chunk: a kernel may make it (on a copy, written back at the end of the call)
        u, t = RND.choice(UPS.select { |x| x[0].start_with?('u') })
        if RND.random < 0.3
          u2, t2 = RND.choice(UPS.select { |x| x[0].start_with?('u') && x[1] == t })
          if u2 != u
            out << format('%s%s, %s = %s, %s', pad, u, u2, gen_expr(env, t, 3, self_fn), gen_expr(env, t, 3, self_fn))
            next
          end
        end
        out << format('%s%s = %s', pad, u, gen_expr(env, t, 3, self_fn))
        next
      end
      cand = env.to_a
      unless cand.empty?
        v, t = RND.choice(cand)
        next if protected_name?(v)
        if RND.random < 0.15 && count_of_type(env, t) >= 2
          # multiple assignment
          vs = []
          env.each { |x, tt| vs << x if tt == t && !protected_name?(x) }
          if vs.size >= 2
            a, b = RND.sample2(vs)
            out << format('%s%s, %s = %s, %s', pad, a, b, gen_expr(env, t, 3, self_fn), gen_expr(env, t, 3, self_fn))
            next
          end
        end
        out << format('%s%s = %s', pad, v, gen_expr(env, t, 3, self_fn))
      end
    elsif k < 0.58 && depth > 0
      n = RND.choice([1, 2, 3])
      parts = [format('%sif %s then', pad, gen_expr(env, 'b', 3, self_fn))]
      parts << gen_block(env.dup, ret, depth - 1, indent + 1, in_loop, self_fn, RND.choice([1, 2]))
      if n >= 2
        parts << format('%selseif %s then', pad, gen_expr(env, 'b', 3, self_fn))
        parts << gen_block(env.dup, ret, depth - 1, indent + 1, in_loop, self_fn, 1)
      end
      if n == 3 || RND.random < 0.3
        parts << format('%selse', pad)
        parts << gen_block(env.dup, ret, depth - 1, indent + 1, in_loop, self_fn, 1)
      end
      parts << format('%send', pad)
      out << parts.join("\n")
    elsif k < 0.70 && depth > 0
      kind = RND.choice(['int', 'int', 'float', 'cnt'])
      e2 = env.dup
      v = fresh('c')
      if kind == 'int'
        start = RND.choice(['1', '0', '-3', '5', gen_expr(env, 'i', 1, self_fn) + ' % 7'])
        limit = RND.choice(['3', '5', '0', '-2', format('(%s) %% 5', gen_expr(env, 'i', 2, self_fn)), format('(%s) %% 4.5', gen_expr(env, 'f', 2, self_fn))])
        step = RND.choice(['', '', ', 1', ', 2', ', -1', ', 3', ', -2'])
        if step.start_with?(', -') && limit.include?('%')
          # a computed limit that is NaN makes `for i = 0, 0/0, -1` count down to the smallest integer (as in Lua): it
          # would not end, so a computed limit stays out of loops that count down
          limit = RND.choice(['-3', '-5', '0', '-2'])
        end
        e2[v] = 'i'
        body = gen_block(e2, ret, depth - 1, indent + 1, true, self_fn, RND.choice([1, 2, 3]))
        out << format("%sfor %s = %s, %s%s do\n%s\n%send", pad, v, start, limit, step, body, pad)
      elsif kind == 'float'
        e2[v] = 'f'
        body = gen_block(e2, ret, depth - 1, indent + 1, true, self_fn, RND.choice([1, 2]))
        out << format("%sfor %s = %s, %s, %s do\n%s\n%send", pad, v, RND.choice(['0.5', '0.0', '1.0', '-1.5']), RND.choice(['3', '2.5', '4.0']), RND.choice(['0.5', '1', '0.75']), body, pad)
      else
        cnt = fresh('c')
        out << format('%slocal %s = 0', pad, cnt)
        e2[cnt] = 'i'
        w = RND.choice(['while', 'repeat'])
        if w == 'while'
          cond = gen_expr(e2, 'b', 2, self_fn)
          body = gen_block(e2, ret, depth - 1, indent + 1, true, self_fn, RND.choice([1, 2]))
        else
          body = gen_block(e2, ret, depth - 1, indent + 1, true, self_fn, RND.choice([1, 2]))
          cond = gen_expr(e2, 'b', 2, self_fn)
        end
        inc = format('%s  %s = %s + 1', pad, cnt, cnt)
        if w == 'while'
          out << format("%swhile %s < 6 and %s do\n%s\n%s\n%send", pad, cnt, cond, inc, body, pad)
        else
          out << format("%srepeat\n%s\n%s\n%suntil %s >= 5 or %s", pad, inc, body, pad, cnt, cond)
        end
      end
    elsif k < 0.76 && in_loop
      out << format('%sif %s then break end', pad, gen_expr(env, 'b', 2, self_fn))
    elsif k < 0.84 && !ret.nil?
      if ret == 'v'
        out << format('%sif %s then return end', pad, gen_expr(env, 'b', 2, self_fn))
      else
        out << format('%sif %s then return %s end', pad, gen_expr(env, 'b', 2, self_fn), gen_expr(env, ret, 3, self_fn))
      end
    elsif k < 0.90 && void_call(env, pad, out)
      # the call is appended by void_call
    else
      t = RND.choice(['i', 'f'])
      n = fresh('l')
      out << format('%slocal %s = %s', pad, n, gen_expr(env, t, 2, self_fn))
      env[n] = t
    end
  end
  out << format('%slocal _ = 0', pad) if out.empty?
  out.join("\n")
end

def gen_func(idx)
  name = format('k%d', idx)
  nparams = RND.choice([1, 2, 2, 3])
  params = []
  recursive = RND.random < 0.3
  params << ['d', 'i'] if recursive
  ['a', 'b', 'c'][0...nparams].each do |p|
    params << [p, RND.choice(['i', 'i', 'f', 'f', 'b', 'n'])]
  end
  ret = RND.choice(['i', 'i', 'f', 'f', 'b', 'v', 'n', 'n'])
  level = [idx, RND.choice([0, 1, 1, 2, 2, 3])].min
  CUR_LEVEL[0] = level
  BUDGET[0] = 2
  SELF_BUDGET[0] = 2
  f = Func.new(name, params, ret, level)
  f.self_ok = recursive
  env = {}
  params.each { |p, t| env[p] = t }
  lines = [format('local function %s(%s)', name, params.map { |p, _| p }.join(', '))]
  if recursive && ret == 'v'
    recursive = false
    f.self_ok = false  # a recursive function without a value: nothing to recurse into
  end
  if recursive
    lines << format('  if d <= 0 then return %s end', gen_expr(env.dup, ret, 2, nil))
  end
  lines << gen_block(env, ret, 2, 1, false, nil, RND.choice([2, 3, 4, 5]))
  if ret != 'v'
    if recursive && RND.random < 0.5  # a tail call of the function itself: a loop in the tier (docs/notes/ast.md, Tiering)
      lines << format('  return %s', self_tail_call(f, env))
    else
      lines << format('  return %s', gen_expr(env, ret, 3, recursive ? f : nil))
    end
  end
  lines << 'end'
  [f, lines.join("\n")]
end

def arg_for(t, wrong)
  if t == 'n'
    t = RND.choice(['i', 'f'])
    wrong = wrong && RND.random < 0.3
  end
  t = RND.choice(['i', 'f', 'b'].reject { |x| x == t }) if wrong
  if t == 'i'
    return RND.choice(['0', '1', '-1', '2', '5', '7', '-3', '100', '65536', '9223372036854775807', '(-9223372036854775807 - 1)', '3037000500', '64'])
  end
  if t == 'f'
    return RND.choice(['0.0', '1.5', '-2.5', '0.1', '3.0', '1e10', '2.0', '-0.5', '100.75'])
  end
  RND.choice(['true', 'false'])
end

def seg_loop(env, ret, indent, tab = false)
  # A loop statement for an on-stack-replacement segment: the kind and the counts vary, the body is random. TAB: statements on the
  # tables of a table segment come before and after it (tab_stmt; ctor_stmt when TAB is :ctor).
  pad = '  ' * indent
  e2 = env.dup
  v = fresh('c')
  kind = RND.choice(['for', 'for', 'forstep', 'fordown', 'forflt', 'while', 'repeat'])
  if ['for', 'forstep', 'fordown'].include?(kind)
    e2[v] = 'i'
  elsif kind == 'forflt'
    e2[v] = 'f'
  end
  if tab
    parts = []
    tab_stmt = lambda { |e, p| tab == :store ? store_stmt(e, p) : tab == :ctor ? ctor_stmt(e, p) : tab_stmt(e, p) }
    RND.choice([1, 2, 3]).times { parts << tab_stmt.call(e2, pad + '  ') }
    if RND.random < 0.4
      parts << gen_block(e2, ret, 2, indent + 1, true, nil, RND.choice([1, 2]))
    else
      vs = e2.keys.select { |x| e2[x] == 'i' && x != v && x != 'a' && x != 'b' }
      parts << format('%s  %s = %s', pad, RND.choice(vs), tab_expr(e2, 'i', 2)) unless vs.empty?
    end
    RND.choice([0, 1, 2]).times { parts << tab_stmt.call(e2, pad + '  ') }
    body = parts.join("\n")
  else
    body = gen_block(e2, ret, 2, indent + 1, true, nil, RND.choice([2, 3, 4]))
  end
  if kind == 'for'
    return format("%sfor %s = %s, %s do\n%s\n%send", pad, v, RND.choice(['1', '0', '-2', '3']), RND.choice(['1', '2', '3', '7', '20', '50']), body, pad)
  end
  if kind == 'forstep'
    return format("%sfor %s = %s, %s, %s do\n%s\n%send", pad, v, RND.choice(['1', '0', '-5']), RND.choice(['9', '30', '60']), RND.choice(['2', '3', '7']), body, pad)
  end
  if kind == 'fordown'
    return format("%sfor %s = %s, %s, %s do\n%s\n%send", pad, v, RND.choice(['10', '40', '3']), RND.choice(['1', '-3', '2']), RND.choice(['-1', '-2', '-3']), body, pad)
  end
  if kind == 'forflt'
    return format("%sfor %s = %s, %s, %s do\n%s\n%send", pad, v, RND.choice(['0.5', '0.0', '1.0', '-1.5']), RND.choice(['3', '9.5', '20.0']), RND.choice(['0.5', '1', '0.75', '0.25']), body, pad)
  end
  cnt = fresh('c')
  pre = format("%slocal %s = 0\n", pad, cnt)
  e2[cnt] = 'i'
  if kind == 'while'
    cond = gen_expr(e2, 'b', 2, nil)
    return format("%s%swhile %s < %s and %s do\n%s  %s = %s + 1\n%s\n%send", pre, pad, cnt, RND.choice(['3', '8', '30']), cond, pad, cnt, cnt, body, pad)
  end
  cond = gen_expr(e2, 'b', 2, nil)
  format("%srepeat\n%s  %s = %s + 1\n%s\n%suntil %s >= %s or %s", pre + pad, pad, cnt, cnt, body, pad, cnt, RND.choice(['3', '8', '30']), cond)
end

def gen_segment(idx)
  # A function that is not a kernel as a whole (it makes a table) and so is only ever compiled by its loops: locals of all four
  # types, a few loops that read and assign them, and a result. It is called three times with arguments that vary.
  name = format('seg%d', idx)
  CUR_LEVEL[0] = 99
  BUDGET[0] = 2
  SELF_BUDGET[0] = 0
  params = [['a', RND.choice(['i', 'f', 'n'])], ['b', RND.choice(['i', 'f', 'b'])]]
  env = {}
  params.each { |p, t| env[p] = t }
  lines = ['local function ' + name + '(a, b)', '  local _tab = {}']
  # a local that a closure captures (it lives in a cell, and a loop that uses it hands it over through the cell), and a local
  # function that the loops may call
  lines << format('  local cap = %s', gen_expr(env, 'i', 2, nil))
  lines << '  local function capget() return cap end'
  env['cap'] = 'i'
  lf = Func.new('lf', [['x', 'i']], 'i', 0)
  lines << format('  local function lf(x) return %s end', gen_expr({ 'x' => 'i' }, 'i', 2, nil))
  FUNCS << lf
  RND.choice([2, 3, 4]).times do
    t = RND.choice(['i', 'f', 'b', 'n', 'n'])
    n = fresh('s')
    lines << format('  local %s = %s', n, gen_expr(env, t == 'n' ? 'i' : t, 2, nil))
    env[n] = t
  end
  ret = RND.choice([nil, nil, 'i', 'f', 'n'])  # None: the function returns its locals; else a loop may return a value of that type
  RND.choice([1, 2, 2, 3]).times do
    if RND.random < 0.8
      lines << seg_loop(env, ret, 1)
    else
      lines << gen_block(env, ret, 2, 1, false, nil, 2)
    end
  end
  lines << '  _tab[1] = 0'
  FUNCS.delete(lf)
  if ret.nil?
    others = env.keys.reject { |v| v == 'a' || v == 'b' }
    lines << ('  return capget(), ' + (others + ['a', 'b']).join(', '))
  else
    lines << ('  return ' + gen_expr(env, ret, 3, nil))
  end
  lines << 'end'
  [name, lines.join("\n")]
end

TABLES = ENV['FUZZ_TABLES'] == '1'

# One statement on the tables of a table segment. `ta` holds integers and floats and never has a hole (its length is the same in
# every Lua): appends, and stores at keys inside it. `tb` holds integers only. `th` is written at any key and with nils, and only
# its truth and its values at given keys are read, never its length. `tf` (a float) and `tn` (an integer) take the sums.
# An expression of type T (i or f) over the locals of ENV and literals only: no upvalue, global or call, which the machine-code
# tier refuses in a loop, so that most of these loops are compiled.
def tab_expr(env, t, depth)
  vs = env.keys.select { |v| env[v] == t }
  return (vs.empty? || RND.random < 0.3 ? lit(t) : RND.choice(vs)) if depth <= 0 || RND.random < 0.3
  l = tab_expr(env, t, depth - 1)
  k = RND.random
  if t == 'i'
    return format('(%s %s %s)', l, RND.choice(['+', '-', '*', '&', '|', '~']), tab_expr(env, 'i', depth - 1)) if k < 0.6
    return format('(%s %s %s)', l, RND.choice(['//', '%']), RND.choice(['3', '7', '-2', '16'])) if k < 0.85
    return format('(%s << %s)', l, RND.choice(['1', '3', '62']))
  end
  return format('(%s %s %s)', l, RND.choice(['+', '-', '*', '/']), tab_expr(env, RND.choice(['f', 'f', 'i']), depth - 1)) if k < 0.85
  format('(%s / %s)', tab_expr(env, 'i', depth - 1), RND.choice(['4', '0.5', '3']))
end

def tab_stmt(env, pad)
  ex = lambda { |t| RND.random < 0.15 ? gen_expr(env, t, 2, nil) : tab_expr(env, t, 2) }
  ka = lambda { format('(%s) %% #ta + 1', ex.call('i')) }
  kb = lambda { format('(%s) %% #tb + 1', ex.call('i')) }
  kh = lambda { format('(%s) %% 23 - 5', ex.call('i')) }
  k = RND.random
  return format('%sta[#ta + 1] = %s', pad, ex.call(RND.choice(['i', 'f']))) if k < 0.2
  return format('%stb[#tb + 1] = %s', pad, ex.call('i')) if k < 0.3
  return format('%sta[%s] = %s', pad, ka.call, ex.call(RND.choice(['i', 'f']))) if k < 0.42
  return format('%stb[%s] = tb[%s]', pad, kb.call, kb.call) if k < 0.5
  return format('%sth[%s] = %s', pad, kh.call, RND.random < 0.2 ? 'nil' : ex.call('i')) if k < 0.62
  return format('%sif th[%s] then tn = tn + 1 end', pad, kh.call) if k < 0.7
  return format('%stf = tf + ta[%s]', pad, ka.call) if k < 0.8
  return format('%stn = tn + tb[%s]', pad, kb.call) if k < 0.88
  return format('%sif ta[%s] < %s then ta[#ta + 1] = #tb end', pad, ka.call, ex.call(RND.choice(['i', 'f']))) if k < 0.95
  format('%sif #ta < %s then tb[#tb + 1] = #ta end', pad, RND.choice(['10', '40', '90']))
end

def gen_tab_segment(idx)
  # A function whose loops write tables (see tab_stmt), called three times: its results are the lengths, the sums of the elements
  # read back in order, and its locals.
  name = format('tseg%d', idx)
  CUR_LEVEL[0] = 99
  BUDGET[0] = 2
  SELF_BUDGET[0] = 0
  env = { 'a' => RND.choice(['i', 'f']), 'b' => RND.choice(['i', 'f']) }
  lines = ['local function ' + name + '(a, b)', '  local ta, tb, th = {1, 2.5, 3}, {4, 5}, {}', '  local tf, tn = 0.0, 0']
  RND.choice([1, 2, 3]).times do
    t = RND.choice(['i', 'f', 'n'])
    n = fresh('s')
    lines << format('  local %s = %s', n, gen_expr(env, t == 'n' ? 'i' : t, 2, nil))
    env[n] = t
  end
  RND.choice([1, 2, 2, 3]).times { lines << seg_loop(env, nil, 1, true) }
  lines << '  local r = 0.0'
  lines << '  for k = 1, #ta do r = r + ta[k] end'
  lines << '  for k = 1, #tb do tn = tn + tb[k] end'
  lines << '  for k = -5, 20 do local v = th[k] if v then tn = tn + v end end'
  lines << ('  return #ta, #tb, r, tn, tf, ' + env.keys.join(', '))
  lines << 'end'
  [name, lines.join("\n")]
end

CTORS = ENV['FUZZ_CTORS'] == '1'

# One statement on the tables of a constructor segment. `ps` is an array of records {x = integer, y = float, integer}, never
# empty; `rec` is one such record and `cur` another, which the loop assigns; `tf` (a float) and `tn` (an integer) take the sums.
# The other tables are locals of the statement.
def ctor_stmt(env, pad)
  ex = lambda { |t| tab_expr(env, t, 2) }
  kp = lambda { format('(%s) %% #ps + 1', ex.call('i')) }
  rc = lambda { format('{x = %s, y = %s, %s}', ex.call('i'), ex.call('f'), ex.call('i')) }
  k = RND.random
  if k < 0.12
    return format('%sdo local p = {%s, %s, %s} p[%s] = p[1] + %s tn = tn + p[1] + p[3] tf = tf + p[2] end', pad, ex.call('i'), ex.call('f'), ex.call('i'),
                  RND.choice(['1', '3']), ex.call('i'))
  end
  return format('%sps[#ps + 1] = %s', pad, rc.call) if k < 0.2
  return format('%sps[%s] = %s', pad, kp.call, RND.random < 0.3 ? 'cur' : rc.call) if k < 0.28
  if k < 0.4
    return format('%sdo local p = ps[%s] p.x = p.x + %s p.y = p.y * 0.5 + %s tf = tf + p.y tn = tn + p[1] end', pad, kp.call, ex.call('i'), ex.call('f'))
  end
  return format('%srec.x = rec.x + %s', pad, ex.call('i')) if k < 0.46
  return format('%srec.y = rec.y * 0.25 + %s', pad, ex.call('f')) if k < 0.52
  return format('%sps[%s].y = %s', pad, kp.call, ex.call('f')) if k < 0.58
  return format('%stn = tn + ps[%s].x', pad, kp.call) if k < 0.64
  if k < 0.72
    return format('%sdo local q = {} q[1] = %s q[2] = %s q[#q + 1] = q[1] tn = tn + #q + q[3] tf = tf + q[2] end', pad, ex.call('i'), ex.call('f'))
  end
  return format('%sif rec.x > %s then rec.n = (rec.n or 0) + 1 cur = rec end', pad, ex.call('i')) if k < 0.78
  return format('%scur = %s', pad, rc.call) if k < 0.86
  return format('%stf = tf + cur.y + cur[1]', pad) if k < 0.9
  if k < 0.96
    return format('%sdo local p = {a = %s, b = %s, %s} p.c = p.a + p[1] tn = tn + p.c tf = tf + p.b end', pad, ex.call('i'), ex.call('f'), ex.call('i'))
  end
  format('%sdo local p = cur local q = {p, rec, %s} tn = tn + #q + q[3] + q[1].x tf = tf + q[2].y end', pad, ex.call('i'))
end

def gen_ctor_segment(idx)
  # A function whose loops make tables (see ctor_stmt), called three times: its results are the count of records, the sums of
  # their fields read back in order, and its locals.
  name = format('cseg%d', idx)
  CUR_LEVEL[0] = 99
  BUDGET[0] = 2
  SELF_BUDGET[0] = 0
  env = { 'a' => RND.choice(['i', 'f']), 'b' => RND.choice(['i', 'f']) }
  lines = ['local function ' + name + '(a, b)', '  local ps, rec, cur = {{x = 1, y = 0.5, 2}}, {x = 3, y = 1.5, 4}, {x = 5, y = 2.5, 6}', '  local tf, tn = 0.0, 0']
  RND.choice([1, 2]).times do
    t = RND.choice(['i', 'f'])
    n = fresh('s')
    lines << format('  local %s = %s', n, tab_expr(env, t, 2))
    env[n] = t
  end
  RND.choice([1, 2, 2, 3]).times { lines << seg_loop(env, nil, 1, :ctor) }
  lines << '  local rx, ry = 0, 0.0'
  lines << '  for k = 1, #ps do local p = ps[k] rx = rx + p.x + p[1] ry = ry + p.y end'
  lines << ('  return #ps, rx, ry, tn, tf, rec.x, rec.y, rec.n, cur.x, cur.y, cur[1], ' + env.keys.join(', '))
  lines << 'end'
  [name, lines.join("\n")]
end

STORES = ['1', '2'].include?(ENV['FUZZ_STORES'])
HOLES = ENV['FUZZ_STORES'] == '2'

# One statement on the tables of a store function (FUZZ_STORES=1): `na` and `nb`
# are the lengths of `ta` (integers and floats) and `tb` (integers), which have no hole and are appended to at `na + 1` and
# `nb + 1`; `th` is written at any key of -5..17, and reading it where nothing was stored fails (a nil in arithmetic) or abandons
# the compiled run. The three may be one table. `tz` is a fuse: its elements are read one after another, and one of them is a string
# that reads as a number (compiled code abandons the run there and the interpreter goes on), and past the last one is a nil (an
# error): a run that fails in the middle of a loop, after it stored.
def store_stmt(env, pad)
  ex = lambda { |t| RND.random < 0.15 ? gen_expr(env, t, 2, nil) : tab_expr(env, t, 2) }
  ka = lambda { format('(%s) %% na + 1', ex.call('i')) }
  kb = lambda { format('(%s) %% nb + 1', ex.call('i')) }
  kh = lambda { format('(%s) %% 23 - 5', ex.call('i')) }
  return format('%sfz = fz + 1 tn = tn + tz[fz]', pad) if RND.random < 0.2
  if RND.random < 0.2
    k = RND.random
    return format('%sna = na + 1 ta[#ta + 1] = %s', pad, ex.call(RND.choice(['i', 'f']))) if k < 0.5
    return format('%stn = tn + #tb * %d', pad, RND.choice([1, 3])) if k < 0.7
    return format('%stf = tf + ta[#ta] - #ta', pad) if k < 0.85 || !HOLES
    return format('%sth[#th + %d] = #th', pad, RND.choice([1, 1, 2, 3])) if k < 0.93
    return format('%stn = tn + #th', pad)
  end
  k = RND.random
  return format('%sna = na + 1 ta[na] = %s', pad, ex.call(RND.choice(['i', 'f']))) if k < 0.18
  return format('%snb = nb + 1 tb[nb] = %s', pad, ex.call('i')) if k < 0.28
  return format('%sta[%s] = %s', pad, ka.call, ex.call(RND.choice(['i', 'f']))) if k < 0.42
  return format('%stb[%s] = tb[%s]', pad, kb.call, kb.call) if k < 0.5
  return format('%sta[%s] = ta[%s] + %s', pad, ka.call, ka.call, ex.call(RND.choice(['i', 'f']))) if k < 0.6
  return format('%sth[%s] = %s', pad, kh.call, ex.call(RND.choice(['i', 'i', 'f']))) if k < 0.72
  return format('%sif th[%s] then tn = tn + 1 end', pad, kh.call) if k < 0.76
  return format('%stn = tn + th[%s]', pad, kh.call) if k < 0.79
  return format('%stf = tf + ta[%s]', pad, ka.call) if k < 0.87
  return format('%stn = tn + tb[%s]', pad, kb.call) if k < 0.93
  format('%sif ta[%s] < %s then na = na + 1 ta[na] = nb end', pad, ka.call, ex.call(RND.choice(['i', 'f'])))
end

def gen_store_func(idx)
  # A function that stores into the tables it is given (see store_stmt). With one result it is a kernel as a whole; with several
  # only its loops are compiled. Its caller makes the tables anew for every call and prints what is in them after it, also when
  # the call failed half way.
  name = format('sk%d', idx)
  CUR_LEVEL[0] = 99
  BUDGET[0] = 2
  SELF_BUDGET[0] = 0
  env = { 'a' => RND.choice(['i', 'f']), 'b' => RND.choice(['i', 'f']) }
  lines = ['local function ' + name + '(ta, tb, th, tz, na, nb, a, b)', '  local tf, tn, fz = 0.0, 0, 0']
  RND.choice([1, 2, 3]).times do
    t = RND.choice(['i', 'f', 'n'])
    n = fresh('s')
    lines << format('  local %s = %s', n, gen_expr(env, t == 'n' ? 'i' : t, 2, nil))
    env[n] = t
  end
  RND.choice([1, 2, 2, 3]).times { lines << seg_loop(env, nil, 1, :store) }
  lines << (RND.random < 0.5 ? '  return tn + na * 1000 + nb' : '  return na, nb, tn, tf, ' + env.keys.join(', '))
  lines << 'end'
  [name, lines.join("\n")]
end

def mutate_ups
  u, t = RND.choice(UPS)
  t = RND.choice(['i', 'f', 'b']) if RND.random < 0.15  # a different type: the compiled code assumed the old one
  v = lit(t)
  format('%s = %s', u, v)
end

out = ['local function show(...) print(...) end', 'local u1, u2, u3 = 7, 2.5, true', 'g1, g2 = 5, 0.5']
if MATH
  out << 'local mfloor, mceil, mmin, mmax, mabs, mfmod, mtointeger = math.floor, math.ceil, math.min, math.max, math.abs, math.fmod, math.tointeger'
  out << 'local msqrt, msin, mcos, mexp, mlog, matan = math.sqrt, math.sin, math.cos, math.exp, math.log, math.atan'
end
NFUNCS.times do |i|
  f, text = gen_func(i)
  text = text.sub('local function', 'function') if RND.random < 0.3  # a global function: called through the globals table
  out << text
  FUNCS << f
  RND.choice([4, 6, 8]).times do
    wrong = RND.random < 0.12
    args = []
    f.params.each do |pname, pt|
      if pname == 'd'
        args << RND.choice(['0', '1', '2', '3', '5'])
      else
        args << arg_for(pt, wrong && RND.random < 0.5)
      end
    end
    args.pop if !args.empty? && RND.random < 0.04  # a missing argument is nil
    out << mutate_ups if RND.random < 0.25
    out << format('show("%s", pcall(%s%s))', f.name, f.name, args.map { |a| ', ' + a }.join)
    out << 'show("ups", u1, u2, u3, g1, g2)'
  end
end
# segments for on-stack replacement (after the rest, so that seeds keep their functions)
seg_count = ARGV.size <= 2 ? RND.choice([0, 0, 1, 2, 3]) : ARGV[2].to_i
seg_count.times do |i|
  name, text = gen_segment(i)
  out << text
  3.times do
    a = arg_for(RND.choice(['i', 'f']), false)
    b = arg_for(RND.choice(['i', 'f', 'b']), RND.random < 0.1)
    out << mutate_ups if RND.random < 0.3
    out << format('show("%s", pcall(%s, %s, %s))', name, name, a, b)
    out << 'show("ups", u1, u2, u3, g1, g2)'
  end
end
if TABLES
  RND.choice([1, 2, 3]).times do |i|
    name, text = gen_tab_segment(i)
    out << text
    3.times do
      out << format('show("%s", pcall(%s, %s, %s))', name, name, arg_for(RND.choice(['i', 'f']), false), arg_for(RND.choice(['i', 'f']), false))  # (a kind the function was not written for is fine: the loops are compiled for what they find)
    end
  end
end
if CTORS
  RND.choice([1, 2, 3]).times do |i|
    name, text = gen_ctor_segment(i)
    out << text
    3.times do
      out << format('show("%s", pcall(%s, %s, %s))', name, name, arg_for(RND.choice(['i', 'f']), false), arg_for(RND.choice(['i', 'f']), false))
    end
  end
end
if STORES
  out << 'local function tsum(t) local s, n = 0, 0 for k = -5, 3000 do local v = t[k] if v ~= nil then s = s + (math.type(v) and v * k or k) n = n + 1 end end return n, s end'
  RND.choice([2, 3, 4]).times do |i|
    name, text = gen_store_func(i)
    out << text
    4.times do
      a = arg_for(RND.choice(['i', 'f']), false)
      b = arg_for(RND.choice(['i', 'f']), false)
      out << 'do'
      out << '  local ta, tb, th = {1, 2.5, 3}, {4, 5}, {}'
      alias_ab = RND.random < 0.2
      out << '  tb = ta' if alias_ab
      out << '  th = ta' if RND.random < 0.1 && (HOLES || !text.include?('#'))  # (stores at keys of `th` make holes)
      out << format('  local tz = {} for i = 1, %d do tz[i] = i end tz[%d] = "7"', RND.choice([20, 45, 90, 1000]), RND.choice([5, 12, 19, 33, 70]))
      out << format('  show("%s", pcall(%s, ta, tb, th, tz, 3, %s, %s, %s))', name, name, alias_ab ? '3' : '2', a, b)
      out << '  show("tables", tsum(ta)) show(tsum(tb)) show(tsum(th))'
      out << 'end'
    end
  end
end
print(out.join("\n") + "\n")
