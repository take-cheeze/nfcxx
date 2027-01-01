# Path B: emit a WebAssembly module (binary format, MVP plus sign extension and bulk memory) from the nfcxx mid-level IR
# text (docs/notes/pathb-stage2.md, sections 6 and 7).
#
# Usage: scripts/mrb.rb scripts/pathb-wasm-emit.rb [FILE.ir | -] > out.wasm
#
# Exit status:
#   0  the module was written to stdout
#   3  refused: the IR has a node, type or marker this emitter does not handle yet; the reason is on stderr
#   1  error: malformed IR text
#
# Usage with --asan (before the file): scripts/mrb.rb scripts/pathb-wasm-emit.rb --asan prog.ir > out.wasm. The mruby
# interpreter has no ENV, so the mode is an argument, and tests/wasm/run.sh passes it when NFCXX_WASM_ASAN=1.
# The mode is an AddressSanitizer-style check (docs/notes/pathb-wasm.md, "AddressSanitizer"): a shadow region at the
# top of the memory, redzones around the static objects, the slots of each frame and the blocks of the heap, and a check
# before each load, store and copy that reports a violation through the import env.__asan_report and traps. Under the
# mode malloc and free are the module's own (a heap between the static data and the stack, where no address is handed
# out twice in a run), not imports. Without --asan the module is the same as before the mode existed, byte for byte.
#
# Usage with --emscripten (before the file): the module of the ILP32 IR (pathb-dump --target linux_riscv32) with the
# exports that the Emscripten JS runtime reads:
# __indirect_function_table (an empty funcref table), __stack_pointer, __data_end and __heap_base (immutable i32
# globals), and __wasm_call_ctors (an empty function: the IR has no constructor list), with the stack functions the glue
# calls (stackSave, stackRestore, stackAlloc and emscripten_stack_*, see emscripten_stack_fns). The layout and the code are
# unchanged. --emscripten-import-memory (with --emscripten) imports env.memory instead of exporting memory.
# --asan and --emscripten are not combined. Without the arguments the module is byte-identical to the one before the
# mode existed. docs/notes/pathb-wasm.md, "Emscripten".
#
# Usage with --memory64 (before the file): the LP64 module with the 64-bit linear memory of the memory64 proposal. The
# memory is declared with an i64 limit, its data segments have i64 offsets, and a memory access takes its address as the
# i64 pointer value, with no wrap to i32. The stack stays in the low 4 GB (its pointer is i32, as in the default module).
# --asan and --emscripten are not combined with it. Without it the module is byte-identical to the one before the mode.
#
# Layout and representation. The IR's layout is LP64 (pointers 8 bytes) by default, and the emitter keeps it: a pointer
# value is an i64, and each memory access wraps it to the i32 address of the 32-bit linear memory. Under --emscripten the
# IR is ILP32 (pointers and long 4 bytes, the model of wasm32), and a pointer is an i32 that needs no wrap (see layout_model).
# Integers of 1, 2 and 4 bytes are i32 values kept canonical (sign- or zero-extended from their width), so a comparison
# or a widening is a plain operation; 8-byte integers are i64, and pointers are i64 (i32 under ILP32); float and double
# are f32 and f64. A register is a wasm local (the IR is not SSA, so a register may be set more than once). A slot is a
# frame in the linear memory: a shadow stack grows down from the top of the memory (global 0). Each function's frame
# starts at the stack pointer it found on entry, minus its frame size, aligned to 16, and the stack pointer is restored
# before each return.
#
# Checked operations. Division by zero, INT_MIN / -1 and float-to-integer conversions out of range or from NaN trap
# through wasm's own traps, which match the IR's checked forms. A shift whose count is not below the width of its left
# operand traps through an explicit `unreachable`. `unreachable` and `trap` trap. The checked arithmetic (cadd csub cmul
# cneg) traps through an explicit `unreachable` when the result does not fit the type (checked_arith).
#
# Calls of functions that the module does not define become imports from the module "env" (the host supplies them).
# An import's signature is the one of its first call.
#
# This milestone handles scalars, pointers, arithmetic, comparisons, conversions, loads and stores, slots, alloca,
# direct calls, if, loop with break and continue, switch (arms that end in a jump, no fallthrough), return, copy, trap
# and unreachable, a body of labels and gotos without loops (dispatch_body), and static data: the defined globals and
# string data, at fixed addresses in the memory, with their initializers.
# Everything else is refused with the reason on stderr: other goto and labels, extern and dynamically initialized
# globals (when used), bit-field access, aggregate parameters, results and arguments, variadic calls, inline assembly,
# VLAs, exceptions and the 16-byte types. Function pointers are slots of a function table (address_taken), and a call
# through one is call_indirect. Those refusals are the next steps, not silent
# drops.

class Refused < StandardError; end   # a node this emitter does not handle (exit status 3)
class BadIR < StandardError; end     # malformed IR text (exit status 1)

# ------------------------------------------------------------------ reading the IR text (as pathb-qbe-emit.rb)

class IRStr
  attr_reader :bytes

  def initialize(bytes)
    @bytes = bytes
  end

  def to_s
    s = "".b
    @bytes.each { |c| s << (c & 255).chr }
    s
  end
end

# A sigil and a quoted name: $"x" (slot), @"x" (static object), &"f" (function).
class IRSym
  attr_reader :sig, :name

  def initialize(sig, name)
    @sig = sig
    @name = name
  end
end

def space_byte?(c)
  (c >= 9 && c <= 13) || (c >= 28 && c <= 32) || c == 0x85 || c == 0xa0
end

def octal?(c)
  c >= 48 && c <= 55
end

def read_string(text, i)
  out = []
  i += 1
  n = text.bytesize
  while true
    raise BadIR, "unterminated string in IR" if i >= n
    c = text.getbyte(i)
    return [out, i + 1] if c == 34
    if c == 92
      i += 1
      raise BadIR, "bad escape at end of IR" if i >= n
      e = text.getbyte(i)
      if e == 110
        out << 10
        i += 1
      elsif e == 34 || e == 92
        out << e
        i += 1
      elsif e >= 48 && e <= 55 && i + 2 < n && octal?(text.getbyte(i + 1)) && octal?(text.getbyte(i + 2))
        out << ((e - 48) * 64 + (text.getbyte(i + 1) - 48) * 8 + (text.getbyte(i + 2) - 48))
        i += 3
      else
        raise BadIR, "unknown escape \\#{e.chr} in IR string"
      end
    else
      out << c
      i += 1
    end
  end
end

def tokenize(text)
  toks = []
  i = 0
  n = text.bytesize
  while i < n
    c = text.getbyte(i)
    if space_byte?(c)
      i += 1
    elsif c == 40 || c == 41
      toks << c.chr
      i += 1
    elsif c == 34
      s, i = read_string(text, i)
      toks << IRStr.new(s)
    elsif (c == 36 || c == 64 || c == 38) && i + 1 < n && text.getbyte(i + 1) == 34
      s, i = read_string(text, i + 1)
      toks << IRSym.new(c.chr, IRStr.new(s).to_s)
    else
      j = i
      while j < n
        d = text.getbyte(j)
        break if space_byte?(d) || d == 40 || d == 41 || d == 34
        j += 1
      end
      toks << text.byteslice(i, j - i)
      i = j
    end
  end
  toks
end

# The list of top-level forms. A form is an Array, or an atom (String, IRStr, IRSym).
def parse_forms(toks)
  stack = [[]]
  toks.each do |t|
    if t.is_a?(String) && t == "("
      stack << []
    elsif t.is_a?(String) && t == ")"
      raise BadIR, "unbalanced ')' in IR" if stack.length == 1
      done = stack.pop
      stack[-1] << done
    else
      stack[-1] << t
    end
  end
  raise BadIR, "unbalanced '(' in IR" if stack.length != 1
  stack[0]
end

def head_of(x)
  x.is_a?(Array) && !x.empty? && x[0].is_a?(String) ? x[0] : nil
end

def form_text(x)
  if x.is_a?(Array)
    "(" + x.map { |y| form_text(y) }.join(" ") + ")"
  elsif x.is_a?(IRSym)
    x.sig + "\"" + x.name + "\""
  elsif x.is_a?(IRStr)
    "\"" + x.to_s + "\""
  else
    x.to_s
  end
end

# The signed 64-bit value with the bit pattern of n (an unsigned constant above 2**63 is negative in an i64).
def signed64(n)
  n &= 0xffffffffffffffff
  n >= 0x8000000000000000 ? n - 0x10000000000000000 : n
end

# A decimal or hexadecimal (0x...) integer, with an optional minus sign.
def as_int(x)
  raise BadIR, "expected an integer, got #{form_text(x)}" unless x.is_a?(String) && x.length > 0
  neg = false
  s = x
  if s[0] == "-"
    neg = true
    s = s[1..-1]
  end
  hex = s.length > 2 && s[0] == "0" && (s[1] == "x" || s[1] == "X")
  s = s[2..-1] if hex
  raise BadIR, "expected an integer, got #{x}" if s.length == 0
  base = hex ? 16 : 10
  v = 0
  s.each_char do |c|
    d = if c >= "0" && c <= "9" then c.ord - 48
        elsif hex && c >= "a" && c <= "f" then c.ord - 87
        elsif hex && c >= "A" && c <= "F" then c.ord - 55
        else raise BadIR, "expected an integer, got #{x}"
        end
    v = v * base + d
  end
  neg ? -v : v
end

# ------------------------------------------------------------------ types
# ["int", size, signed, bool], ["float", size], ["ptr", pointee], ["void"]

VOID = ["void"]
SCALARS = {
  "bool" => ["int", 1, false, true],
  "char" => ["int", 1, true, false],
  "signed_char" => ["int", 1, true, false],
  "unsigned_char" => ["int", 1, false, false],
  "short" => ["int", 2, true, false],
  "unsigned_short" => ["int", 2, false, false],
  "int" => ["int", 4, true, false],
  "unsigned_int" => ["int", 4, false, false],
  "long" => ["int", 8, true, false],
  "unsigned_long" => ["int", 8, false, false],
  "long_long" => ["int", 8, true, false],
  "unsigned_long_long" => ["int", 8, false, false],
  "float" => ["float", 4],
  "double" => ["float", 8],
}

# The data model. LP64 is the IR's default. ILP32 (the layout of EDG's linux_riscv32 target, which pathb-dump selects with
# --target) is the model of Emscripten's wasm32: pointers and long are 4 bytes. The IR's (layout ...) header gives the
# model (layout_model), and emit_module sets these once per run: $ptr_bytes is the pointer size, $scalars the table of
# the integer sizes. Under LP64 they are the tables above, so the module is the one emitted before they existed.
SCALARS_ILP32 = SCALARS.merge("long" => ["int", 4, true, false], "unsigned_long" => ["int", 4, false, false])
LAYOUT_LP64 = { "short" => 2, "int" => 4, "long" => 8, "long_long" => 8, "pointer" => 8, "float" => 4, "double" => 8 }
LAYOUT_ILP32 = { "short" => 2, "int" => 4, "long" => 4, "long_long" => 8, "pointer" => 4, "float" => 4, "double" => 8 }
$ptr_bytes = 8
$scalars = SCALARS

# The model that a layout names: :lp64 or :ilp32. sizes is the header's (layout ...) as a Hash (empty when the IR has
# none, which is LP64, as the QBE emitter takes it). long_double is not checked: no 16-byte type is emitted.
def layout_model(sizes)
  return :lp64 if sizes.empty?
  s = sizes.reject { |k, _| k == "long_double" }
  return :lp64 if s == LAYOUT_LP64
  return :ilp32 if s == LAYOUT_ILP32
  raise Refused, "layout #{sizes.map { |k, v| "#{k} #{v}" }.join(", ")} is neither LP64 nor ILP32"
end

# The wasm type of a pointer: i64 under LP64, i32 under ILP32 (the linear memory's address).
def ptr_wtype
  $ptr_bytes == 8 ? :i64 : :i32
end

def parse_type(x)
  if x.is_a?(String)
    return VOID if x == "void"
    return $scalars[x] if $scalars.key?(x)
    raise Refused, "type #{x}"
  end
  raise BadIR, "bad type form #{form_text(x)}" if !x.is_a?(Array) || x.empty?
  head = x[0]
  # a pointer's pointee is not needed to emit it (a pointer is an i64, whatever it points to)
  return ["ptr", nil] if head == "ptr"
  return parse_type(x[1]) if head == "const" || head == "volatile"
  # (array N ELEM): N is "?" for a variable-length array, which has no size here
  return ["array", x[1] == "?" ? nil : as_int(x[1]), parse_type(x[2])] if head == "array"
  raise Refused, "aggregate type #{head}" if head == "struct" || head == "class" || head == "union"
  raise Refused, "type form (#{head} ...)"
end

# The size and alignment of an object of type t, from the layout of the IR (scalars and arrays of them).
def type_size(t)
  return $ptr_bytes if t[0] == "ptr"
  return t[1] if t[0] == "int" || t[0] == "float"
  if t[0] == "array"
    raise Refused, "variable-length array" if t[1].nil?
    return t[1] * type_size(t[2])
  end
  raise Refused, "size of #{t[0]}"
end

def type_align(t)
  return type_align(t[2]) if t[0] == "array"
  type_size(t)
end

def void_type?(t)
  t[0] == "void"
end

def bool_type?(t)
  t[0] == "int" && t[3]
end

# The wasm value type of an IR type: :i32 for integers up to 4 bytes (bool included), :i64 for 8-byte integers and
# pointers, :f32 and :f64 for the floats. nil for void.
def wtype(t)
  return nil if void_type?(t)
  if t[0] == "int"
    return :i32 if t[1] <= 4
    return :i64 if t[1] == 8
    raise Refused, "integer of #{t[1]} bytes"
  end
  return ptr_wtype if t[0] == "ptr"
  if t[0] == "float"
    return :f32 if t[1] == 4
    return :f64 if t[1] == 8
    raise Refused, "float of #{t[1]} bytes"
  end
  raise Refused, "value of type #{t[0]}"
end

# ------------------------------------------------------------------ bytes

def uleb(n, out)
  raise BadIR, "negative size or index in LEB128" if n < 0
  loop do
    b = n & 0x7f
    n >>= 7
    if n != 0
      out << (b | 0x80)
    else
      out << b
      break
    end
  end
  out
end

def sleb(v, out)
  loop do
    b = v & 0x7f
    v >>= 7
    done = (v == 0 && (b & 0x40) == 0) || (v == -1 && (b & 0x40) != 0)
    out << (done ? b : (b | 0x80))
    break if done
  end
  out
end

def name_bytes(s, out)
  uleb(s.bytesize, out)
  s.each_byte { |b| out << b }
  out
end

def section(id, body, out)
  out << id
  uleb(body.length, out)
  body.each { |b| out << b }
end

VT = { :i32 => 0x7f, :i64 => 0x7e, :f32 => 0x7d, :f64 => 0x7c }

# ------------------------------------------------------------------ module

class Module_
  attr_reader :types, :imports, :import_index, :defined_index
  attr_accessor :data_end, :segments   # the end of the static objects; [address, bytes] of each data segment
  attr_accessor :asan, :pages, :stack_top, :shadow_base, :check_type, :check_index   # the ASan mode (see emit_module)
  attr_accessor :emscripten, :import_memory, :ctors_type, :ctors_index   # the Emscripten mode (see encode_module)
  attr_accessor :null_funcs   # the weak functions whose address is null (see weak_null_functions)
  attr_accessor :threads   # --threads: a shared memory, imported as env.memory, with the stack pointer exported (see emit_module)
  attr_accessor :init_type, :init_index   # --threads: __nfcxx_init, which applies the passive data once (see emit_module)
  attr_accessor :entry_type, :entry_index, :call_type   # --threads: __nfcxx_thread_entry(slot, arg) calls through the table
  attr_accessor :tls_start, :tls_size     # --threads: the thread-local group, [tls_start, tls_start + tls_size) (see build_statics)
  attr_accessor :memory64   # the 64-bit memory (--memory64): memory addresses are i64 (see push_addr)
  attr_accessor :stack_fns   # --emscripten: the stack functions [name, type index, body] (see emscripten_stack_fns)
  attr_accessor :heap_base, :heap_end   # asan: the heap region [heap_base, heap_end) (see asan_setup)
  attr_accessor :alloc_index, :alloc_type   # asan: the function index and the type of malloc and free (name => ...)
  attr_accessor :table   # the functions whose address is taken: name => slot of the function table (from 1)
  attr_accessor :indirect_calls   # a call_indirect is in the module (the table is then declared, empty if no address is taken)

  def initialize(defs)
    @defs = defs                 # name => the (function ...) form
    @statics = {}                # name => StaticObj
    @types = []                  # [params, result] pairs of wasm value types
    @type_index = {}
    @imports = []                # [name, type index]
    @import_index = {}           # name => function index
    @defined_index = {}          # name => function index (after the imports)
    @table = {}
    @null_funcs = []             # weak functions the module declares and neither defines nor calls (see weak_null_functions)
  end

  # The value of the function address &"name": its slot in the table (address_taken found every one).
  def table_slot(name)
    return 0 if @null_funcs.include?(name)   # a weak function that is not there: its address is null
    @table.fetch(name) { raise BadIR, "function address &\"#{name}\" not in the table" }
  end

  def type_of(params, result)
    key = [params, result]
    unless @type_index.key?(key)
      @type_index[key] = @types.length
      @types << key
    end
    @type_index[key]
  end

  # A call of a function the module does not define: an import, with the signature of its first call.
  def import_of(name, params, result)
    unless @import_index.key?(name)
      @import_index[name] = @imports.length
      @imports << [name, type_of(params, result)]
    end
    @import_index[name]
  end

  def defines?(name)
    @defs.key?(name)
  end

  # Whether the module defines NAME with a variadic parameter list (its ellipsis; see setup and call).
  def variadic?(name)
    f = @defs[name]
    return false unless f
    f.any? { |p| head_of(p) == "params" && p.drop(1).any? { |q| head_of(q) == "ellipsis" } }
  end

  # The static objects of the module (defined globals and string data), by name. Each has its address (see
  # layout_statics); an object the module does not define is refused where it is used.
  def add_statics(objs)
    @statics = {}
    objs.each do |o|
      raise BadIR, "static object #{o.name} defined twice" if @statics.key?(o.name)
      @statics[o.name] = o
    end
  end

  def static_addr(name)
    static_obj(name).addr
  end

  # The object of a name. A use of one that has no storage here (an extern or dynamically initialized global) is refused.
  def static_obj(name)
    o = @statics.fetch(name) { raise Refused, "static object @\"#{name}\" is not defined in this module" }
    raise Refused, o.refusal unless o.refusal.nil?
    o
  end
end

# ------------------------------------------------------------------ static data

# A static object: a defined global (init is its (init ITEM*) form) or string data (data is true, and bytes holds it).
# addr is its address in the linear memory; bytes is its contents, size bytes long.
class StaticObj
  # refusal: the reason a use of the object is refused (no storage here: an extern or dynamic global), or nil
  attr_accessor :name, :size, :align, :init, :data, :bytes, :addr, :refusal
  attr_accessor :tls   # a thread-local object (its refusal is cleared under --threads: see build_statics)
  attr_accessor :weak, :weak_null   # an extern (weak) object: weak_null when undefined here, its address is 0 (see build_statics)

  def initialize(name, size, align, init, data)
    @name = name
    @size = size
    @align = align
    @init = init
    @data = data
    @bytes = nil
    @addr = nil
    @refusal = nil
    @tls = false
  end
end

# Address 0 is no object, so a null pointer never points at one.
STATIC_BASE = 16

# ASan mode. The shadow byte of the granule (8 bytes) at address a is the byte at shadow_base + a / 8: 0 when the granule
# is addressable, k in 1..7 when its first k bytes are, and a poison code (>= 0x80) otherwise, as in libasan. The codes
# are libasan's: a stack redzone 0xf1, a global redzone 0xf9, and 0xf5 for the frame of a function that has returned.
ASAN_RZ = 32                  # the redzone before and after each object (a static object or a slot)
ASAN_STACK_RZ = 0xf1
ASAN_GLOBAL_RZ = 0xf9
ASAN_RETURN = 0xf5
# The heap (asan only, see asan_setup and asan_malloc_body): a redzone of a block is 0xfa (libasan's heap left and right
# redzones, both reported as heap-buffer-overflow), and a freed block's granules are 0xfd (heap-use-after-free). The
# allocator's own reports are not shadow codes: a free of a block that is not allocated, and a free of an address the
# allocator did not return. The host maps them to their kinds (tests/wasm/host.cjs).
ASAN_HEAP_RZ = 0xfa
ASAN_HEAP_FREED = 0xfd
ASAN_BAD_FREE = 0x100
ASAN_INVALID_FREE = 0x101
ASAN_OUT_OF_MEMORY = 0x102   # malloc could not hold the request (its size is the report's address; see the host)
HEAP_SIZE = 262144           # the heap: a fixed region of this many bytes, which malloc does not grow (no memory.grow)
ALLOC_SIGS = { "malloc" => [[:i64], :i64], "free" => [[:i64], nil] }   # the allocator's signatures (params, result)
# The atomic builtins (GCC's __atomic_* and __sync_*, with a 4- or 8-byte size suffix) and what each is: [kind, operation].
# The read-modify-write operations' opcodes (the threads proposal, 0xfe prefix) are in ATOMIC_RMW: [i32, i64]. All of them
# are sequentially consistent, so the memory order argument is not used.
ATOMIC_BUILTINS = {
  "__atomic_load_n" => [:load, nil], "__atomic_store_n" => [:store, nil],
  "__atomic_exchange_n" => [:rmw, "xchg"], "__sync_lock_test_and_set" => [:rmw, "xchg"],
  "__atomic_fetch_add" => [:rmw, "add"], "__sync_fetch_and_add" => [:rmw, "add"],
  "__atomic_fetch_sub" => [:rmw, "sub"], "__sync_fetch_and_sub" => [:rmw, "sub"],
  "__atomic_fetch_and" => [:rmw, "and"], "__sync_fetch_and_and" => [:rmw, "and"],
  "__atomic_fetch_or" => [:rmw, "or"], "__sync_fetch_and_or" => [:rmw, "or"],
  "__atomic_fetch_xor" => [:rmw, "xor"], "__sync_fetch_and_xor" => [:rmw, "xor"],
  "__sync_val_compare_and_swap" => [:cas, nil],
  # the sized forms GCC's front end lowers the builtins to: the value is returned, except compare_exchange, whose expected
  # value is passed by address and set to the old value
  "__atomic_load" => [:load, nil], "__atomic_store" => [:store, nil],
  "__atomic_exchange" => [:rmw, "xchg"], "__atomic_compare_exchange" => [:cas_ptr, nil],
}.freeze
ATOMIC_FENCES = ["__atomic_thread_fence", "__sync_synchronize"].freeze
ATOMIC_RMW = { "add" => [0x1e, 0x1f], "sub" => [0x25, 0x26], "and" => [0x2c, 0x2d], "or" => [0x33, 0x34],
               "xor" => [0x3a, 0x3b], "xchg" => [0x41, 0x42] }.freeze

# (global "NAME" TYPE BYTES ALIGN [(static)|(weak)] INIT): a defined global with its initializer. The TYPE is not needed:
# the size and alignment come from BYTES and ALIGN. An extern declaration, a thread-local and a dynamic initializer are
# refused.
def parse_global(f)
  raise BadIR, "global form too short: #{form_text(f)}" if f.length < 6
  raise BadIR, "global name is not a string" unless f[1].is_a?(IRStr)
  name = f[1].to_s
  size = as_int(f[3].to_s)
  align = as_int(f[4].to_s)
  raise BadIR, "global #{name}: alignment #{align} is not a power of two" unless align >= 1 && (align & (align - 1)) == 0
  rest = f.drop(5)
  weak = rest.any? { |p| head_of(p) == "weak" }
  rest = rest.reject { |p| head_of(p) == "static" || head_of(p) == "weak" }
  thread = rest.any? { |p| head_of(p) == "thread" }
  rest = rest.reject { |p| head_of(p) == "thread" }
  raise BadIR, "global #{name}: expected one INIT" if rest.length != 1
  init = rest[0]
  h = head_of(init)
  raise BadIR, "global #{name}: unknown INIT #{form_text(init)}" if h != "init" && h != "extern" && h != "unsupported"
  o = StaticObj.new(name, size, align, h == "init" ? init : nil, false)
  # no storage here: a use of the object is refused, and a declaration that nothing uses is not
  o.tls = thread
  o.weak = weak
  if thread && h != "extern"
    # a thread-local with an initializer: build_statics lowers it (one copy, or a block per thread under --threads)
    o.refusal = "thread-local global #{name} (not lowered)"
  elsif h == "extern"
    o.refusal = "extern global #{name} (declared here, defined elsewhere: no storage in this module)"
  elsif h == "unsupported"
    o.refusal = "global #{name}: #{form_text(init)}"
  end
  o
end

# (data "NAME" TYPE (string "...")): string data, an array of bytes padded with zeros to its type's size.
def parse_data(d)
  raise BadIR, "data form too short: #{form_text(d)}" if d.length != 4 || !d[1].is_a?(IRStr)
  name = d[1].to_s
  ty = parse_type(d[2])
  raise BadIR, "data #{name} is not an array" if ty[0] != "array" || ty[1].nil?
  text = d[3]
  raise Refused, "data #{name}: #{form_text(text)}" if head_of(text) != "string"
  elem = ty[2]
  raise Refused, "wide string data #{name} (not lowered)" unless elem[0] == "int" && elem[1] == 1
  raise BadIR, "string data #{name}: no string" unless text[1].is_a?(IRStr)
  raw = text[1].bytes.dup
  raise BadIR, "string data #{name} longer than its array" if raw.length > ty[1]
  bytes = raw + [0] * (ty[1] - raw.length)
  o = StaticObj.new(name, ty[1], 1, nil, true)
  o.bytes = bytes
  o
end

# Gives each object an address, in order, after address 0. Returns the end of the data: the stack starts above it.
# With asan, each object is 8-byte aligned and has a redzone before it and after the last one (a granule of the
# redzone is never shared with an object), so that the shadow of the data is whole granules.
def layout_statics(objs, asan = false)
  pos = STATIC_BASE
  # --threads: the thread-local objects are one group at the end, so that each thread's copy is a block of the same layout
  # (build_statics finds the group's range in the layout)
  objs = objs.reject(&:tls) + objs.select(&:tls)
  seen_tls = false
  objs.each do |o|
    next unless o.refusal.nil? && !o.weak_null   # no storage for those
    al = asan && o.align < 8 ? 8 : o.align
    if o.tls && !seen_tls
      # the group starts on a 16-byte boundary: a block of the same layout keeps every object's alignment
      pos = (pos + 15) / 16 * 16
      seen_tls = true
    end
    pos += ASAN_RZ if asan
    pos = (pos + al - 1) / al * al
    o.addr = pos
    pos += o.size
    pos = (pos + 7) / 8 * 8 if asan
  end
  pos += ASAN_RZ if asan && objs.any? { |o| o.refusal.nil? }
  pos
end

# ASan: the shadow of the static data, as [address, bytes] data segments. A granule of a redzone is ASAN_GLOBAL_RZ, the
# last granule of an object whose size is not a multiple of 8 holds its size mod 8, and the other granules are 0 (the
# memory starts zeroed). Null page granules are left at 0: no static object is there and no check reports them.
def static_shadow(objs, data_end, shadow_base)
  codes = Array.new(data_end / 8, 0)
  cur = STATIC_BASE / 8
  objs.each do |o|
    next unless o.refusal.nil?
    g = o.addr / 8
    (cur...g).each { |i| codes[i] = ASAN_GLOBAL_RZ }
    codes[g + o.size / 8] = o.size % 8 if o.size % 8 != 0
    cur = g + (o.size + 7) / 8
  end
  (cur...codes.length).each { |i| codes[i] = ASAN_GLOBAL_RZ }
  segs = []
  i = 0
  while i < codes.length
    if codes[i] == 0
      i += 1
      next
    end
    j = i
    j += 1 while j < codes.length && codes[j] != 0
    segs << [shadow_base + i, codes[i...j]]
    i = j
  end
  segs
end

# The little-endian bytes of an integer of n bytes.
def le_bytes(v, n)
  (0...n).map { |i| (v >> (8 * i)) & 255 }
end

# The contents of a defined global from its (init ITEM*) form. The items are (scalar OFF TYPE VALUE), (addr OFF TYPE
# TARGET ADD), (bytes OFF N @"string"), (zero OFF N) and (bitfield OFF UNIT BOFF WIDTH TYPE VALUE). The bytes of the
# other items are written first; a bit-field's bits are ORed in after them, since the bit-fields share bytes.
def static_contents(mod, o)
  items = []                               # [offset, length, bit-field?, bytes (nil: zero) or [[byte, bits]...]]
  o.init.drop(1).each do |it|
    h = head_of(it)
    if h == "scalar"
      off = as_int(it[1].to_s)
      ty = parse_type(it[2])
      val = it[3]
      size = type_size(ty)
      if head_of(val) == "null"
        items << [off, size, false, nil]
      elsif head_of(val) == "const" && ty[0] == "float"
        v = float_value(val[2].to_s)
        items << [off, size, false, (size == 4 ? [to_float32(v)].pack("e") : [v].pack("E")).bytes]
      elsif head_of(val) == "const" && (ty[0] == "int" || ty[0] == "ptr")
        items << [off, size, false, le_bytes(as_int(val[2].to_s), size)]
      else
        raise Refused, "scalar item operand #{form_text(val)}"
      end
    elsif h == "addr"
      off = as_int(it[1].to_s)
      ty = parse_type(it[2])
      target = it[3]
      add = as_int(it[4].to_s)
      # a pointer, or an integer as wide as one (a vtable's offset entries hold an address as a long)
      raise Refused, "address item of type #{form_text(it[2])} (not a pointer)" unless ty[0] == "ptr" || (ty[0] == "int" && ty[1] == $ptr_bytes)
      raise Refused, "address item target #{form_text(target)}" unless target.is_a?(IRSym)
      if target.sig != "&" && mod.static_obj(target.name).tls
        raise Refused, "address of the thread-local #{target.name} in static data (not lowered)"
      end
      value = target.sig == "&" ? mod.table_slot(target.name) : mod.static_addr(target.name)
      items << [off, $ptr_bytes, false, le_bytes(value + add, $ptr_bytes)]
    elsif h == "bytes"
      off = as_int(it[1].to_s)
      n = as_int(it[2].to_s)
      src = it[3]
      raise Refused, "bytes item from #{form_text(src)}" unless src.is_a?(IRSym) && src.sig == "@"
      so = mod.static_obj(src.name)
      raise Refused, "bytes item from the global #{src.name} (only string data)" unless so.data
      raise BadIR, "bytes item of #{n} bytes from a #{so.bytes.length}-byte string" if so.bytes.length != n
      items << [off, n, false, so.bytes]
    elsif h == "zero"
      off = as_int(it[1].to_s)
      n = as_int(it[2].to_s)
      items << [off, n, false, nil] if n != 0
    elsif h == "bitfield"
      raise BadIR, "bitfield item form" if it.length != 7
      off = as_int(it[1].to_s)
      unit = as_int(it[2].to_s)
      boff = as_int(it[3].to_s)
      width = as_int(it[4].to_s)
      raise BadIR, "bitfield item: unit #{unit}" unless [1, 2, 4, 8].include?(unit)
      raise BadIR, "bitfield item: bits #{boff}+#{width} outside a #{unit}-byte unit" if width < 1 || boff < 0 || boff + width > unit * 8
      raise Refused, "bitfield item operand #{form_text(it[6])}" if head_of(it[6]) != "const"
      v = as_int(it[6][2].to_s) & ((1 << width) - 1)
      bits = {}
      width.times do |i|
        pos = off * 8 + boff + i
        bits[pos / 8] = (bits[pos / 8] || 0) | (((v >> i) & 1) << (pos % 8))
      end
      keys = bits.keys.sort
      items << [keys[0], keys[-1] - keys[0] + 1, true, keys.map { |b| [b, bits[b]] }]
    elsif h == "unsupported"
      raise Refused, form_text(it)
    else
      raise BadIR, "unknown initializer item #{form_text(it)}"
    end
  end
  # no two items overlap, except bit-fields among themselves
  items.sort! { |a, b| a[0] <=> b[0] }
  max_end = 0
  max_bf = false
  items.each do |it|
    off = it[0]
    len = it[1]
    raise BadIR, "initializer runs past the size of #{o.name}" if off < 0 || off + len > o.size
    if off < max_end && !(it[2] && max_bf)
      raise BadIR, "initializer items overlap at offset #{off} in #{o.name}"
    end
    if off + len > max_end
      max_end = off + len
      max_bf = it[2]
    end
  end
  buf = Array.new(o.size, 0)
  items.each do |it|
    next if it[2] || it[3].nil?
    it[3].each_with_index { |b, i| buf[it[0] + i] = b }
  end
  items.each do |it|
    next unless it[2]
    it[3].each { |b, bits| buf[b] |= bits }
  end
  buf
end

# The static objects of the module, with their addresses and contents, in the order of the forms.
# The EH runtime's thread-local symbols (see build_statics).
EH_RUNTIME_TLS = %w[__curr_eh_stack_entry __eh_curr_region].freeze

def build_statics(mod, objs, asan = false)
  mod.add_statics(objs)
# A thread-local object has storage: under --threads it is the group of per-thread blocks (its copies); without it the
  # module is one thread, so the object is an ordinary static (one copy, as the single thread's).
  objs.each do |o|
    next unless o.tls && o.refusal.to_s.start_with?("thread-local")
    o.refusal = nil
    o.tls = mod.threads
  end
  # The EH runtime's thread-locals (defined by the runtime, which this module does not link): without --threads they get
  # zeroed storage, so the references to them lower. The module still refuses throw and catch, so the EH stack is never
  # used by it; a module with a throw is refused where it throws.
  objs.each do |o|
    next unless !mod.threads && EH_RUNTIME_TLS.include?(o.name) && o.refusal.to_s.start_with?("extern global")
    o.refusal = nil
    o.init = ["init"]                      # no initializer items: all zero
    o.tls = false
  end
  # An extern weak object that the module does not define is null: its address is 0 and it has no storage (a comparison
  # of its address, as weak code does, is then a comparison with null).
  objs.each do |o|
    next unless o.weak && o.refusal.to_s.start_with?("extern global")
    o.refusal = nil
    o.weak_null = true
    o.addr = 0
    o.data = true
    o.bytes = []
  end
  end_addr = layout_statics(objs, asan)
  # An object whose contents this emitter cannot lower (a type it does not have, such as the std::float16_t constants
  # of <numbers> that every C++ program declares) is refused where it is used, not here: most are never used. An object
  # that points at a refused one is refused too, so the contents are made again until no new refusal appears.
  loop do
    refused = false
    objs.each do |o|
      next if o.data || !o.refusal.nil?
      begin
        o.bytes = static_contents(mod, o)
      rescue Refused => e
        o.refusal = "global #{o.name}: #{e.message}"
        o.bytes = nil
        refused = true
      end
    end
    break unless refused
  end
  # the thread-local group: [tls_start, tls_start + tls_size), 16-aligned; the main thread's block is the group itself
  tls = objs.select { |o| o.tls && o.refusal.nil? }
  unless tls.empty?
    mod.tls_start = tls.map(&:addr).min / 16 * 16
    mod.tls_size = (tls.map { |o| o.addr + o.size }.max - mod.tls_start + 15) / 16 * 16
  end
  end_addr
end

# The value of a float constant's text (the IR prints the infinities and NaN by name).
# The single nearest to the double v, as a double. The front end prints FLT_MAX as 3.4028235E38, a double just above it, which rounds to
# FLT_MAX (to an infinity only from 2**128 - 2**103); CRuby's pack("e") makes an infinity of any double above FLT_MAX.
def to_float32(v)
  return v if v.nan? || v.abs <= 3.4028234663852886e+38 || v.abs >= 3.4028235677973366e+38
  v < 0 ? -3.4028234663852886e+38 : 3.4028234663852886e+38
end

def float_value(text)
  return Float::INFINITY if text == "+Infinity" || text == "Infinity"
  return -Float::INFINITY if text == "-Infinity"
  return Float::NAN if text == "NaN" || text == "nan" || text == "+NaN" || text == "-NaN"
  text.to_f
end

# ------------------------------------------------------------------ function bodies

class Fn
  attr_reader :type_index

  def initialize(mod, form)
    @mod = mod
    @form = form
    @code = []
    @labels = []             # the open structured constructs, innermost last: [:brk] [:loop] [:cont] [:if] [:named NAME]
    @loop_names = {}         # a named loop's name => its id (break NAME, continue NAME)
    @regs = {}               # "%N" => [wasm local index, wasm type, IR type]
    @slots = {}              # name => frame offset
    @slot_sizes = {}         # name => size of the slot (a byval argument's copy is as big as its source)
    @byval_tmp = {}          # the byval argument form (by identity) => frame offset of its copy in this frame
    @frame = 0
    @va_block = {}                  # the frame offset of each variadic call's argument block (see byval_scan)
    @param_types = []        # wasm types of the parameters, in order
    @local_types = []        # wasm types of the locals after the parameters, in index order
    @result = nil            # wasm type of the result, nil for void
    @cont = {}               # label name => the loop it continues (the label at the end of its body)
    @brk = {}                # label name => the loop it leaves (the label just after the loop)
    @loop_n = 0
    @pending_brk = nil       # the label that follows the loop being compiled
    @asan = mod.asan
    @frame_codes = []        # asan: the granule codes of the frame (see layout_asan_slots)
  end

  def e(*bytes)
    bytes.each { |b| @code << b }
  end

  def leb_u(n)
    uleb(n, @code)
  end

  def leb_s(n)
    sleb(n, @code)
  end

  def memarg
    e(0x00)                  # alignment 1 (a hint: 0 is always valid)
    e(0x00)                  # offset 0
  end

  # ---- the header: return type, parameters, slots, body

  def setup
    ret = nil
    params = []
    slot_list = []           # asan: [name, size, align] of each slot, laid out after the loop
    body_start = nil
    @form.each_with_index do |f, i|
      next if i < 2
      h = head_of(f)
      if h == "ret"
        ret = parse_type(f[1])
      elsif h == "params"
        f.drop(1).each_with_index do |p, k|
          if head_of(p) == "ellipsis"
            # the variadic arguments are in a block of the caller's frame (see call): its address is the last parameter.
            # The va_list is the System V one with every argument in the overflow area (see vastart, vaarg).
            raise Refused, "variadic function in an asan module (not lowered)" if @asan
            raise Refused, "variadic function in an ILP32 module (not lowered)" unless $ptr_bytes == 8
            raise BadIR, "ellipsis is not the last parameter" unless k == f.length - 2
            @variadic = true
            params << [ptr_wtype, ["ptr", nil], "%va.block"]
            next
          end
          if head_of(p) == "sret"
            # (sret %N (struct ...)): the hidden pointer where the result is written; the function returns void
            raise BadIR, "bad sret parameter #{form_text(p)}" unless p.length == 3
            reg = p[1].to_s
            raise BadIR, "parameter register #{reg} twice" if params.any? { |q| q[2] == reg }
            params << [ptr_wtype, ["ptr", nil], reg]
            next
          end
          raise Refused, "parameter form #{form_text(p)}" unless head_of(p) == "param"
          raise Refused, "a nested function whose address is taken (no code can be made at run time)" if p.length == 5 && head_of(p[4]) == "static-chain"
          raise BadIR, "bad parameter #{form_text(p)}" unless p.length == 4
          if head_of(p[3]) == "byval"
            # (param %N "x" (byval (struct ...))): the address of the caller's copy (the caller makes it, see call)
            raise Refused, "aggregate parameter in an asan module (not lowered)" if @asan
            reg = p[1].to_s
            raise BadIR, "parameter register #{reg} twice" if params.any? { |q| q[2] == reg }
            params << [ptr_wtype, ["ptr", nil], reg]
            next
          end
          # the register is any %N (EDG numbers the parameters from %0, llvm-to-pathb.rb from %1); it is the
          # parameter's wasm local, k
          reg = p[1].to_s
          raise BadIR, "bad parameter register #{reg}" unless reg.start_with?("%")
          raise BadIR, "parameter register #{reg} twice" if params.any? { |q| q[2] == reg }
          ty = parse_type(p[3])
          raise Refused, "aggregate parameter #{form_text(p)}" if wtype(ty).nil? || !(ty[0] == "int" || ty[0] == "ptr" || ty[0] == "float")
          params << [wtype(ty), ty, reg]
        end
      elsif h == "static" || h == "weak"
        # linkage: (static), and (weak) or (weak attr), which in a module of one translation unit is a definition
        nil
      elsif h == "slot"
        # (slot "x" TYPE [SIZE ALIGN]): the size and alignment are given for aggregates, and a scalar has its own
        if f.length == 5
          size = as_int(f[3])
          align = as_int(f[4])
        else
          slot_ty = parse_type(f[2])
          size = type_size(slot_ty)
          align = type_align(slot_ty)
        end
        align = 1 if align < 1
        if @asan
          slot_list << [f[1].to_s, size, align]
        else
          @frame = (@frame + align - 1) / align * align
          @slots[f[1].to_s] = @frame
          @slot_sizes[f[1].to_s] = size
          @frame += size
        end
      else
        body_start = i if body_start.nil?
      end
    end
    raise BadIR, "function without a return type" if ret.nil?
    layout_asan_slots(slot_list) if @asan
    @ret = ret
    @result = wtype(ret)
    byval_scan(@form) unless @asan
    @frame = (@frame + 15) / 16 * 16
    @param_types = params.map { |p| p[0] }
    @va_block_local = params.index { |p| p[2] == "%va.block" }   # the variadic arguments' block (see vastart)
    params.each_with_index { |p, k| @regs[p[2]] = [k, p[0], p[1]] }
    # locals after the parameters: the stack pointer on entry, this frame's base and a 64-bit scratch, then one local per
    # register declared by a let
    @old_local = params.length
    @fp_local = params.length + 1
    @tmp64 = params.length + 2
    @local_types << :i32 << :i32 << :i64
    @next_local = params.length + 3
    if @asan
      # asan: a scratch i32 for the address of a checked access (the check reads it back, see asan_addr)
      @tmp32 = @next_local
      @local_types << :i32
      @next_local += 1
    end
    if @mod.threads
      # --threads: two i32 scratch locals for a compare-and-swap whose expected value is passed by address
      @atom_a = @next_local
      @atom_b = @next_local + 1
      @local_types << :i32 << :i32
      @next_local += 2
    end
    if uses_bitfield?(@form)
      # an i32 scratch for the address of a bit-field's storage unit (see bfload, bfstore)
      @bf_addr = @next_local
      @local_types << :i32
      @next_local += 1
    end
    if uses_va?(@form)
      # two pointer-width scratch locals: the va_list's address and the overflow area's pointer (see vastart, vaarg)
      @va_tmp = @next_local
      @va_p = @next_local + 1
      @local_types << ptr_wtype << ptr_wtype
      @next_local += 2
    end
    if uses_vla?(@form)
      # a pointer-width and an i32 scratch for __vla_alloc and __vla_dealloc (see vla_call)
      @vla_p = @next_local
      @vla_sp = @next_local + 1
      @local_types << ptr_wtype << :i32
      @next_local += 2
    end
    if uses_narrow_cf2i?(@form)
      # an i32 scratch for the value of a float conversion to a 1- or 2-byte integer (see cf2i_narrow)
      @cf2i_tmp = @next_local
      @local_types << :i32
      @next_local += 1
    end
    @body = body_forms
    @body.each { |s| collect_lets(s) }
    @type_index = @mod.type_of(@param_types, @result)
  end

  # The forms that make up the body (everything after the header).
  def body_forms
    @form.drop(2).reject do |f|
      h = head_of(f)
      h == "ret" || h == "params" || h == "static" || h == "weak" || h == "slot"
    end
  end

  def collect_lets(s)
    return unless s.is_a?(Array)
    if head_of(s) == "let"
      name = s[1]
      raise BadIR, "let without a register: #{form_text(s)}" unless name.is_a?(String) && name[0] == "%"
      raise BadIR, "register #{name} declared twice" if @regs.key?(name)
      ty = parse_type(s[2])
      w = wtype(ty)
      raise Refused, "let of a void value" if w.nil?
      @regs[name] = [@next_local, w, ty]
      @local_types << w
      @next_local += 1
    end
    s.drop(1).each { |c| collect_lets(c) if c.is_a?(Array) }
  end

  def reg_info(name)
    @regs.fetch(name) { raise BadIR, "unknown register #{name}" }
  end

  def slot_offset(name)
    @slots.fetch(name) { raise Refused, "unknown slot $\"#{name}\"" }
  end

  # A byval argument is copied into a hidden slot of this frame (the callee owns the copy, so it may change it): each such
  # argument of a call in the body gets its own slot, as big as its source slot, laid out with the others.
  def byval_scan(x)
    return unless x.is_a?(Array)
    if head_of(x) == "call" && head_of(x[3]) == "variadic"
      # the variadic arguments of a call: one 8-byte slot each (at least one, so the block is never empty)
      nvar = x.length - 4 - as_int(x[3][1].to_s)
      @frame = (@frame + 7) / 8 * 8
      @va_block[x.object_id] = @frame
      @frame += 8 * [nvar, 1].max
    end
    if head_of(x) == "call"
      x.drop(3).each do |a|
        next unless head_of(a) == "byval"
        src = a[2]
        raise Refused, "byval argument from something other than a slot (not lowered)" unless src.is_a?(IRSym) && src.sig == "$"
        size = @slot_sizes.fetch(src.name) { raise Refused, "byval argument from an unknown slot #{src.name}" }
        @frame = (@frame + 7) / 8 * 8
        @byval_tmp[a.object_id] = @frame
        @frame += size
      end
    end
    x.each { |y| byval_scan(y) }
  end

  # An aggregate argument: sret passes the address where the result goes; byval copies the source into the call's hidden
  # slot and passes that copy's address.
  def push_aggregate_arg(a)
    if head_of(a) == "sret"
      push_op(a[2], ptr_wtype)
      return
    end
    src = a[2]
    off = @byval_tmp.fetch(a.object_id) { raise BadIR, "byval argument without its copy slot" }
    size = @slot_sizes.fetch(src.name)
    e(0x20); leb_u(@fp_local); e(0x41); leb_s(off); e(0x6a)   # memory.copy: destination (the copy)
    push_addr(src)                                             # source
    e(0x41); leb_s(size)                                       # length
    e(0xfc, 0x0a, 0x00, 0x00)
    push_slot_ptr(off)
  end

  # The pointer value of a frame offset (a pointer is an i64 under LP64, an i32 address otherwise).
  def push_slot_ptr(off)
    e(0x20); leb_u(@fp_local)
    e(0x41); leb_s(off)
    e(0x6a)                                # i32.add
    e(0xad) if $ptr_bytes == 8             # i64.extend_i32_u
  end

  # asan: each slot is an object of its own, 8-byte aligned, with a redzone of ASAN_RZ bytes before it and after the last
  # one, so a granule holds the bytes of one object only. Sets the frame size (a multiple of 16) and the granule codes
  # of the frame: the redzones, the objects' granules (0) and the partial granule of an object whose size is not a
  # multiple of 8 (its size mod 8).
  def layout_asan_slots(list)
    pos = 0
    objs = []
    list.each do |name, size, align|
      pos += ASAN_RZ
      a = align < 8 ? 8 : align
      pos = (pos + a - 1) / a * a
      @slots[name] = pos
      objs << [pos, size]
      pos = (pos + size + 7) / 8 * 8
    end
    pos += ASAN_RZ unless list.empty?
    pos = (pos + 15) / 16 * 16
    @frame = pos
    @frame_codes = Array.new(pos / 8, ASAN_STACK_RZ)
    objs.each do |off, size|
      g = off / 8
      (size / 8).times { |i| @frame_codes[g + i] = 0 }
      @frame_codes[g + size / 8] = size % 8 if size % 8 != 0
    end
  end

  # ---- operands

  # The IR type of an operand (a pointer for a slot address).
  def op_type(op)
    if op.is_a?(String) && op[0] == "%"
      return reg_info(op)[2]
    end
    if op.is_a?(IRSym)
      @mod.static_addr(op.name) if op.sig == "@"    # checks that the object is defined here
      return ["ptr", nil]
    end
    return parse_type(op[1]) if head_of(op) == "const"
    return ["ptr", nil] if head_of(op) == "null"
    raise Refused, "operand #{form_text(op)}"
  end

  # Pushes an operand in its natural wasm type (a slot address and a null pointer are i64). With want, the operand must
  # have that wasm type: the IR is typed, and an operand of another type is malformed.
  def push_op(op, want = nil)
    t = op_wtype(op)
    if want && t != want
      raise BadIR, "operand #{form_text(op)} has wasm type #{t.inspect} where #{want.inspect} is needed"
    end
    if op.is_a?(String) && op[0] == "%"
      e(0x20); leb_u(reg_info(op)[0])
    elsif op.is_a?(IRSym) && op.sig == "@"
      push_static_addr(op.name)            # the address of the static object
    elsif op.is_a?(IRSym) && op.sig == "&"
      ptr_const(@mod.table_slot(op.name))    # a function's address: its slot in the table
    elsif op.is_a?(IRSym)
      e(0x20); leb_u(@fp_local)
      e(0x41); leb_s(slot_offset(op.name))
      e(0x6a)                              # i32.add
      e(0xad) if $ptr_bytes == 8           # i64.extend_i32_u (the address is an i32 under ILP32)
    elsif head_of(op) == "null"
      ptr_const(0)
    else
      push_const(parse_type(op[1]), op[2])
    end
    t
  end

  # The address of a static object as a pointer. A thread-local object's address is its block's base (global 1, __tls_base,
  # set per thread) plus its offset in the group: under --threads the main thread's base is the group itself.
  def push_static_addr(name)
    o = @mod.static_obj(name)
    unless o.tls
      ptr_const(o.addr)
      return
    end
    e(0x23); leb_u(1)                      # global.get 1: __tls_base
    e(0x41); leb_s(o.addr - @mod.tls_start); e(0x6a)   # i32.const offset; i32.add
    e(0xad) if $ptr_bytes == 8             # i64.extend_i32_u (a pointer is an i64 under LP64)
  end

  # The wasm type of an operand, without pushing it.
  def op_wtype(op)
    if op.is_a?(IRSym)
      @mod.static_addr(op.name) if op.sig == "@"
      return ptr_wtype
    end
    return reg_info(op)[1] if op.is_a?(String) && op[0] == "%"
    return ptr_wtype if head_of(op) == "null"
    return wtype(parse_type(op[1])) if head_of(op) == "const"
    raise Refused, "operand #{form_text(op)}"
  end

  # Pushes an operand as the address of memory: an i32 (the 32-bit linear memory), or under --memory64 an i64, which is
  # the pointer value itself. A slot's address is computed as an i32 from the frame base (the stack is below 4 GB), and
  # is extended to i64 under --memory64.
  def push_addr(op)
    if op.is_a?(IRSym) && op.sig == "$"
      e(0x20); leb_u(@fp_local)
      e(0x41); leb_s(slot_offset(op.name))
      e(0x6a)
      e(0xad) if @mod.memory64             # i64.extend_i32_u
    else
      push_op(op, ptr_wtype)
      e(0xa7) if $ptr_bytes == 8 && !@mod.memory64   # i32.wrap_i64 (an i32 address needs no wrap)
    end
  end

  # The address of a memory access of size bytes: in asan mode it is checked first (asan_addr).
  def mem_addr(op, size)
    if @asan
      asan_addr(op, size)
    else
      push_addr(op)
    end
  end

  # An integer constant of the memory's address width: the length of memory.copy, i64 under --memory64, else i32.
  def mem_const(n)
    e(@mod.memory64 ? 0x42 : 0x41); leb_s(n)
  end

  def run_time_length?(x)
    x.is_a?(String) && x[0] == "%"
  end

  # The length of memory.copy or memory.fill: the constant n, or the register x (an i64 under LP64) at the memory's
  # address width.
  def mem_length(x, n)
    return mem_const(n) if n
    w = push_op(x)
    if @mod.memory64
      e(0xad) if w == :i32                 # i64.extend_i32_u
    elsif w == :i64
      e(0xa7)                              # i32.wrap_i64
    end
  end

  # asan: pushes the address of an access of size bytes after a call of the check, which traps on a violation. The
  # address goes through the scratch local, since the check takes it as an argument and the access needs it again.
  def asan_addr(op, size)
    push_addr(op)
    e(0x22); leb_u(@tmp32)                 # local.tee
    if size.is_a?(Integer)
      e(0x41); leb_s(size)
    else
      e(0xa7) if push_op(size) == :i64     # a run-time size (a register), as the check's i32
    end
    e(0x10); leb_u(@mod.check_index)       # call the check: (address, size)
    e(0x20); leb_u(@tmp32)                 # local.get: the address of the access
  end

  # asan: memory.fill of the shadow of granules [g0, g0 + len) of this frame with code. The frame base is a multiple of 16,
  # so its granules are whole: the shadow of the granule at fp + 8 * g is at shadow_base + fp / 8 + g.
  def asan_fill(g0, len, code)
    e(0x20); leb_u(@fp_local)
    e(0x41); leb_s(3); e(0x76)             # i32.shr_u: fp / 8
    e(0x41); leb_s(@mod.shadow_base + g0); e(0x6a)
    e(0x41); leb_s(code)
    e(0x41); leb_s(len)
    e(0xfc, 0x0b, 0x00)                    # memory.fill
  end

  # asan: the redzones and objects of the frame, as the shadow of its granules, runs of equal codes at a time.
  def asan_poison_frame
    runs = []
    @frame_codes.each_with_index do |c, g|
      if !runs.empty? && runs[-1][2] == c
        runs[-1][1] += 1
      else
        runs << [g, 1, c]
      end
    end
    runs.each { |g0, len, code| asan_fill(g0, len, code) }
  end

  # Pushes an integer operand as an i64, sign-extended when sext is set, else by the signedness of its type.
  def push_i64(op, sext)
    ty = op_type(op)
    raise Refused, "non-integer where an integer is needed" unless ty[0] == "int" || ty[0] == "ptr"
    push_op(op)
    return if wtype(ty) == :i64
    e((ty[0] == "int" && (sext || ty[2])) ? 0xac : 0xad)   # i64.extend_i32_s / _u (an address is unsigned)
  end

  # Pushes an index operand (an integer) as the pointer width, sign-extended when it is narrower (as the IR says).
  # Under LP64 this is push_i64; under ILP32 an i64 index is wrapped and an i32 one is used as it is.
  def push_index(op)
    return push_i64(op, true) if $ptr_bytes == 8
    ty = op_type(op)
    raise Refused, "non-integer where an integer is needed" unless ty[0] == "int"
    push_op(op)
    e(0xa7) if wtype(ty) == :i64         # i32.wrap_i64
  end

  # An integer constant of the pointer width (the address of an object, an offset, 0 for null).
  def ptr_const(n)
    if $ptr_bytes == 8
      e(0x42); leb_s(n)
    else
      n &= 0xffffffff
      n -= 0x100000000 if n >= 0x80000000
      e(0x41); leb_s(n)
    end
  end

  # Pointer-width arithmetic: i64 under LP64, i32 under ILP32. op is :add, :sub, :mul or :div_s.
  def ptr_arith(op)
    e(($ptr_bytes == 8 ? { :add => 0x7c, :sub => 0x7d, :mul => 0x7e, :div_s => 0x7f } :
                         { :add => 0x6a, :sub => 0x6b, :mul => 0x6c, :div_s => 0x6d })[op])
  end

  def push_const(ty, v)
    if ty[0] == "float"
      val = float_value(v.to_s)
      if ty[1] == 4
        e(0x43); [to_float32(val)].pack("e").each_byte { |b| e(b) }
      else
        e(0x44); [val].pack("E").each_byte { |b| e(b) }
      end
      return
    end
    raise Refused, "constant of type #{ty[0]}" unless ty[0] == "int" || ty[0] == "ptr"
    n = as_int(v.to_s)
    if wtype(ty) == :i32
      n &= 0xffffffff
      n -= 0x100000000 if n >= 0x80000000
      e(0x41); leb_s(n)
    else
      n &= 0xffffffffffffffff
      n -= 0x10000000000000000 if n >= 0x8000000000000000
      e(0x42); leb_s(n)
    end
  end

  # Canonical form of an i32 value of integer type ty: sign or zero extended from its width, bool as 0 or 1.
  def normalize(ty)
    return unless ty[0] == "int"
    if ty[3]
      e(0x41); leb_s(0); e(0x47)           # ne 0
    elsif ty[1] == 1
      if ty[2]
        e(0xc0)                            # i32.extend8_s
      else
        e(0x41); leb_s(0xff); e(0x71)      # and 0xff
      end
    elsif ty[1] == 2
      if ty[2]
        e(0xc1)                            # i32.extend16_s
      else
        e(0x41); leb_s(0xffff); e(0x71)    # and 0xffff
      end
    end
  end

  def float_type?(ty)
    ty[0] == "float"
  end

  # ---- rvalues: each leaves one value on the wasm stack and returns its wasm type

  def rval(x)
    # a bare operand: a register, or the address of a static object, a slot or a function
    return push_op(x) if (x.is_a?(String) && x[0] == "%") || x.is_a?(IRSym)
    h = head_of(x)
    case h
    when "load", "load.v"
      ty = parse_type(x[1])
      raise Refused, "load of #{ty[0]}" if wtype(ty).nil?
      mem_addr(x[2], type_size(ty))
      load_op(ty)
      wtype(ty)
    when "wadd", "wsub", "wmul"
      ty = parse_type(x[1])
      raise Refused, "#{h} of a non-integer" unless ty[0] == "int"
      w = wtype(ty)
      push_op(x[2], w); push_op(x[3], w)
      base = { "wadd" => 0x6a, "wsub" => 0x6b, "wmul" => 0x6c }[h]
      e(w == :i32 ? base : base + 0x12)   # the i64 forms are 0x12 above the i32 ones (0x7c, 0x7d, 0x7e)
      normalize(ty)
      w
    when "wneg"
      ty = parse_type(x[1])
      raise Refused, "wneg of a non-integer" unless ty[0] == "int"
      w = wtype(ty)
      e(w == :i32 ? 0x41 : 0x42); leb_s(0)
      push_op(x[2], w)
      e(w == :i32 ? 0x6b : 0x7d)           # sub
      normalize(ty)
      w
    when "cadd", "csub", "cmul", "cneg"
      checked_arith(h, x)
    when "alloca"
      # (alloca SIZE): SIZE bytes below the stack pointer, aligned to 16, live until the function returns (its return
      # puts back the stack pointer of the entry, restore_sp)
      raise Refused, "alloca under --asan (the shadow of a dynamic frame)" if @asan
      e(0x23); leb_u(0)                    # global.get 0
      push_i64(x[1], false)
      e(0xa7)                              # i32.wrap_i64
      e(0x41); leb_s(15); e(0x6a)          # + 15
      e(0x41); leb_s(-16); e(0x71)         # & -16
      e(0x6b)                              # i32.sub
      e(0x24); leb_u(0)                    # global.set 0
      e(0x23); leb_u(0)
      e(0xad) if $ptr_bytes == 8           # i64.extend_i32_u
      $ptr_bytes == 8 ? :i64 : :i32
    when "cdiv", "crem"
      ty = parse_type(x[1])
      raise Refused, "#{h} of a non-integer" unless ty[0] == "int"
      w = wtype(ty)
      push_op(x[2], w); push_op(x[3], w)
      if h == "cdiv"
        e(w == :i32 ? (ty[2] ? 0x6d : 0x6e) : (ty[2] ? 0x7f : 0x80))
      else
        e(w == :i32 ? (ty[2] ? 0x6f : 0x70) : (ty[2] ? 0x81 : 0x82))
      end
      normalize(ty)
      w
    when "cshl", "cshr", "wshl"
      ty = parse_type(x[1])
      raise Refused, "#{h} of a non-integer" unless ty[0] == "int"
      w = wtype(ty)
      bits = ty[1] * 8
      left = h != "cshr"
      # the count, as an i64: a count at or above the width (a negative count reads as huge) traps
      push_i64(x[3], false)
      e(0x21); leb_u(@tmp64)
      e(0x20); leb_u(@tmp64)
      e(0x42); leb_s(bits)
      e(0x5a)                              # i64.ge_u
      e(0x04, 0x40); e(0x00); e(0x0b)      # if unreachable end
      push_op(x[2])
      e(0x20); leb_u(@tmp64)
      e(0xa7) if w == :i32                 # the count as i32
      if w == :i32
        e(left ? 0x74 : (ty[2] ? 0x75 : 0x76))
      else
        e(left ? 0x86 : (ty[2] ? 0x87 : 0x88))
      end
      normalize(ty)
      w
    when "fadd", "fsub", "fmul", "fdiv"
      ty = parse_type(x[1])
      raise Refused, "#{h} of a non-float" unless float_type?(ty)
      push_op(x[2], wtype(ty)); push_op(x[3], wtype(ty))
      base = { "fadd" => 0, "fsub" => 1, "fmul" => 2, "fdiv" => 3 }[h]
      e(ty[1] == 4 ? 0x92 + base : 0xa0 + base)
      ty[1] == 4 ? :f32 : :f64
    when "fneg"
      ty = parse_type(x[1])
      raise Refused, "fneg of a non-float" unless float_type?(ty)
      push_op(x[2])
      e(ty[1] == 4 ? 0x8c : 0x9a)
      ty[1] == 4 ? :f32 : :f64
    when "and", "or", "xor"
      ty = parse_type(x[1])
      raise Refused, "#{h} of a non-integer" unless ty[0] == "int"
      w = wtype(ty)
      push_op(x[2], w); push_op(x[3], w)
      base = { "and" => 0, "or" => 1, "xor" => 2 }[h]
      e(w == :i32 ? 0x71 + base : 0x83 + base)
      w
    when "not"
      ty = parse_type(x[1])
      if bool_type?(ty)
        push_op(x[2])
        e(0x45)                            # i32.eqz
        :i32
      else
        raise Refused, "not of a non-integer" unless ty[0] == "int"
        w = wtype(ty)
        push_op(x[2])
        e(w == :i32 ? 0x41 : 0x42); leb_s(-1)
        e(w == :i32 ? 0x73 : 0x85)         # xor with -1
        normalize(ty)
        w
      end
    when "eq", "ne"
      ty = op_type(x[2])
      w = wtype(ty)
      push_op(x[2], w); push_op(x[3], w)
      eq = h == "eq"
      if w == :f32 then e(eq ? 0x5b : 0x5c)
      elsif w == :f64 then e(eq ? 0x61 : 0x62)
      elsif w == :i32 then e(eq ? 0x46 : 0x47)
      else e(eq ? 0x51 : 0x52)
      end
      :i32
    when "lt.s", "lt.u", "le.s", "le.u"
      ty = op_type(x[2])
      raise Refused, "#{h} of a non-integer" unless ty[0] == "int" || ty[0] == "ptr"
      w = wtype(ty)
      push_op(x[2], w); push_op(x[3], w)
      code = { "lt.s" => [0x48, 0x53], "lt.u" => [0x49, 0x54], "le.s" => [0x4c, 0x57], "le.u" => [0x4d, 0x58] }[h]
      e(w == :i32 ? code[0] : code[1])
      :i32
    when "lt.f", "le.f"
      ty = op_type(x[2])
      raise Refused, "#{h} of a non-float" unless float_type?(ty)
      push_op(x[2], wtype(ty)); push_op(x[3], wtype(ty))
      if ty[1] == 4
        e(h == "lt.f" ? 0x5d : 0x5f)
      else
        e(h == "lt.f" ? 0x63 : 0x65)
      end
      :i32
    when "iconv"
      dst = parse_type(x[1])
      raise Refused, "iconv to a non-integer" unless dst[0] == "int"
      src = op_type(x[2])
      raise Refused, "iconv from a non-integer" unless src[0] == "int" || src[0] == "ptr"
      sw = wtype(src)
      push_op(x[2])
      if wtype(dst) == :i64
        e((src[0] == "int" && src[2]) ? 0xac : 0xad) if sw == :i32
        :i64
      else
        e(0xa7) if sw == :i64
        normalize(dst)
        :i32
      end
    when "p2i"
      dst = parse_type(x[1])
      raise Refused, "p2i to a non-integer" unless dst[0] == "int"
      push_op(x[2])
      if wtype(dst) == :i32
        e(0xa7) if ptr_wtype == :i64       # i32.wrap_i64 (an i32 address needs no wrap)
        normalize(dst)
        :i32
      else
        e(0xad) if ptr_wtype == :i32       # i64.extend_i32_u: an address is unsigned
        :i64
      end
    when "i2p"
      src = op_type(x[2])
      raise Refused, "i2p from a non-integer" unless src[0] == "int"
      push_op(x[2])
      if ptr_wtype == :i64
        e(src[2] ? 0xac : 0xad) if wtype(src) == :i32
      else
        e(0xa7) if wtype(src) == :i64      # i32.wrap_i64
      end
      ptr_wtype
    when "i2f", "u2f"
      dst = parse_type(x[1])
      raise Refused, "i2f to a non-float" unless float_type?(dst)
      src = op_type(x[2])
      raise Refused, "i2f from a non-integer" unless src[0] == "int"
      push_op(x[2])
      signed = src[2] && !src[3]
      sw = wtype(src)
      if dst[1] == 4
        e(sw == :i32 ? (signed ? 0xb2 : 0xb3) : (signed ? 0xb4 : 0xb5))
        :f32
      else
        e(sw == :i32 ? (signed ? 0xb7 : 0xb8) : (signed ? 0xb9 : 0xba))
        :f64
      end
    when "fconv"
      dst = parse_type(x[1])
      raise Refused, "fconv to a non-float" unless float_type?(dst)
      src = op_type(x[2])
      raise Refused, "fconv from a non-float" unless float_type?(src)
      push_op(x[2])
      if dst[1] == 8 && src[1] == 4
        e(0xbb)
      elsif dst[1] == 4 && src[1] == 8
        e(0xb6)
      end
      dst[1] == 4 ? :f32 : :f64
    when "cf2i"
      dst = parse_type(x[1])
      raise Refused, "cf2i to a non-integer" unless dst[0] == "int"
      src = op_type(x[2])
      raise Refused, "cf2i from a non-float" unless float_type?(src)
      if dst[1] < 4
        return cf2i_narrow(dst, src, x[2])
      end
      push_op(x[2])
      w = wtype(dst)
      if src[1] == 4
        e(w == :i32 ? (dst[2] ? 0xa8 : 0xa9) : (dst[2] ? 0xae : 0xaf))
      else
        e(w == :i32 ? (dst[2] ? 0xaa : 0xab) : (dst[2] ? 0xb0 : 0xb1))
      end
      w
    when "bitcast"
      dst = parse_type(x[1])
      src = op_type(x[2])
      push_op(x[2])
      if wtype(dst) != wtype(src)
        # the bits of a float as an integer of its size, or back (llvm-to-pathb.rb's bitcast i32 to float)
        op = { [:f32, :i32] => 0xbc, [:f64, :i64] => 0xbd, [:i32, :f32] => 0xbe, [:i64, :f64] => 0xbf }[[wtype(src), wtype(dst)]]
        raise Refused, "bitcast between #{src[0]} and #{dst[0]}" if op.nil? || (dst[0] == "int" && dst[1] < 4)
        e(op)
      end
      wtype(dst)
    when "const"
      push_const(parse_type(x[1]), x[2])
      wtype(parse_type(x[1]))
    when "null"
      ptr_const(0)
      ptr_wtype
    when "offset"
      # (offset ADDR N): no type; the result is a pointer
      push_op(x[1])
      ptr_const(as_int(x[2]))
      ptr_arith(:add)
      ptr_wtype
    when "index"
      # (index BASE IDX SIZE): no type; the result is a pointer. The index is sign-extended, as the IR says.
      push_op(x[1])
      push_index(x[2])
      ptr_const(as_int(x[3]))
      ptr_arith(:mul)
      ptr_arith(:add)
      ptr_wtype
    when "pdiff"
      # (pdiff A B SIZE): no type; the result is the pointer difference, a long (the width of a pointer in both models)
      push_op(x[1]); push_op(x[2])
      ptr_arith(:sub)
      ptr_const(as_int(x[3]))
      ptr_arith(:div_s)
      wtype($scalars["long"])
    when "call"
      call(x)
    when "bfload", "bfload.v"
      bfload(x)
    when "vaarg"
      vaarg(x)
    when "unsupported"
      raise Refused, unsupported_text(x)
    else
      raise Refused, "value form (#{h} ...)"
    end
  end

  def load_op(ty)
    if ty[0] == "int"
      case ty[1]
      when 1 then e(ty[2] && !ty[3] ? 0x2c : 0x2d)   # i32.load8_s / _u (bool: 0 or 1)
      when 2 then e(ty[2] ? 0x2e : 0x2f)
      when 4 then e(0x28)
      when 8 then e(0x29)
      else raise Refused, "load of #{ty[1]} bytes"
      end
    elsif ty[0] == "ptr"
      e($ptr_bytes == 8 ? 0x29 : 0x28)     # i64.load / i32.load
    else
      e(ty[1] == 4 ? 0x2a : 0x2b)
    end
    memarg
  end

  def store_op(ty)
    if ty[0] == "int"
      case ty[1]
      when 1 then e(0x3a)
      when 2 then e(0x3b)
      when 4 then e(0x36)
      when 8 then e(0x37)
      else raise Refused, "store of #{ty[1]} bytes"
      end
    elsif ty[0] == "ptr"
      e($ptr_bytes == 8 ? 0x37 : 0x36)     # i64.store / i32.store
    else
      e(ty[1] == 4 ? 0x38 : 0x39)
    end
    memarg
  end

  # (call TYPE CALLEE ARG*): pushes the arguments and calls. Returns the wasm type of the result, nil for void.
  def call(x)
    ret = parse_type(x[1])
    callee = x[2]
    args = x.drop(3)
    variadic = head_of(args[0]) == "variadic"
    if variadic
      # (variadic N): the first N arguments are the named ones; the rest go in the block (below)
      nfixed = as_int(args[0][1].to_s)
      vargs = args.drop(1 + nfixed)
      args = args[1, nfixed]
    end
    if callee.is_a?(IRSym) && callee.sig == "&" && @mod.null_funcs.include?(callee.name)
      e(0x00)                              # unreachable: a weak function that is not there
      return wtype(ret)
    end
    # aggregates (byval, sret) go by address between the module's own functions: the module's convention, not the host's
    aggregate = args.any? { |a| %w[byval sret].include?(head_of(a)) }
    if aggregate
      raise Refused, "aggregate argument in an asan or memory64 module (not lowered)" if @asan || @mod.memory64
      direct = callee.is_a?(IRSym) && callee.sig == "&"
      raise Refused, "aggregate argument to #{callee.name} (an import: the host's ABI does not pass aggregates this way)" if direct && !@mod.defines?(callee.name)
    end
    if callee.is_a?(IRSym) && callee.sig == "&" && VLA_CALLS.include?(callee.name) && !@mod.defines?(callee.name)
      return vla_call(callee.name, args)
    end
    if variadic
      # a variadic call: the callee is a function the module defines with an ellipsis, and the arguments after the named
      # ones are stored in the block of this frame (byval_scan reserved it); the block's address is the last argument
      # (a call of an import or through a pointer stays refused: the host's ABI for variadic calls is not lowered)
      raise Refused, "variadic call" unless callee.is_a?(IRSym) && callee.sig == "&" && @mod.defines?(callee.name) && @mod.variadic?(callee.name)
      raise Refused, "variadic call in an asan or ILP32 module (not lowered)" if @asan || $ptr_bytes != 8
      off = @va_block.fetch(x.object_id) { raise BadIR, "variadic call without its argument block" }
      vargs.each_with_index do |a, i|
        raise Refused, "variadic argument of aggregate type (not lowered)" if %w[byval sret].include?(head_of(a))
        ty = op_type(a)
        raise Refused, "variadic argument of #{ty[0]}" unless ty[0] == "int" || ty[0] == "ptr" || ty[0] == "float"
        raise Refused, "variadic argument of #{type_size(ty)} bytes (an argument is 8 bytes here)" if type_size(ty) > 8
        e(0x20); leb_u(@fp_local); e(0x41); leb_s(off + 8 * i); e(0x6a)   # the slot's address, in the memory's form
        e(0xad) if @mod.memory64                                          # i64.extend_i32_u
        push_op(a)
        store_op(ty)
      end
      args = args + [:va_block]
    end
    # --threads only: without a shared memory the atomics stay what they were (imports, as the Emscripten runtime may provide them)
    if @mod.threads && callee.is_a?(IRSym) && callee.sig == "&" && !@mod.defines?(callee.name) && atomic_builtin(callee.name)
      return atomic_call(callee.name, args)
    end
    arg_types = args.map { |a| a == :va_block || %w[byval sret].include?(head_of(a)) ? ptr_wtype : wtype(op_type(a)) }
    args.each do |a|
      if a == :va_block
        push_slot_ptr(@va_block.fetch(x.object_id))
      elsif %w[byval sret].include?(head_of(a))
        push_aggregate_arg(a)
      else
        push_op(a)
      end
    end
    unless callee.is_a?(IRSym) && callee.sig == "&"
      # through a function pointer: its value is a slot of the table, and the call's types are the signature, which
      # call_indirect checks (a mismatch, or the null slot 0, traps)
      w = push_op(callee)
      e(0xa7) if w == :i64                 # i32.wrap_i64: the table index
      @mod.indirect_calls = true
      e(0x11); leb_u(@mod.type_of(arg_types, wtype(ret))); e(0x00)
      return wtype(ret)
    end
    name = callee.name
    idx = if @mod.defines?(name)
            @mod.defined_index.fetch(name) { raise BadIR, "no index for #{name}" }
          elsif @asan && ALLOC_SIGS.key?(name)
            # asan: malloc and free are the module's own (asan_malloc_body, asan_free_body), so the call takes their
            # signature; a call with another one is refused rather than emitted with the wrong arguments
            params, result = ALLOC_SIGS[name]
            unless arg_types == params && wtype(ret) == result
              raise Refused, "#{name} called with a signature other than #{params.inspect} -> #{result.inspect} (the asan allocator's)"
            end
            @mod.alloc_index.fetch(name)
          else
            @mod.import_of(name, arg_types, wtype(ret))
          end
    e(0x10); leb_u(idx)
    wtype(ret)
  end

  # ---- variable-length arrays. EDG lowers a VLA to calls of __vla_alloc(slot, bytes), which stores the storage's address
  # in the slot, and __vla_dealloc(slot) at the end of the scope. The storage is taken from the shadow stack, as alloca
  # takes it: a header of 16 bytes holds the stack pointer before the allocation, and the block follows it. A dealloc of
  # the block on top of the stack puts that pointer back; otherwise the block lives until the function returns (C's
  # scopes nest, so the usual case is the top). A block that would reach the static data traps.
  VLA_CALLS = %w[__vla_alloc __vla_dealloc].freeze

  def uses_vla?(x)
    return false unless x.is_a?(Array)
    return true if head_of(x) == "call" && x[2].is_a?(IRSym) && VLA_CALLS.include?(x[2].name)
    x.any? { |y| uses_vla?(y) }
  end

  def vla_call(name, args)
    raise Refused, "variable-length array under --asan (the asan runtime keeps its own records)" if @asan
    if name == "__vla_alloc"
      raise Refused, "__vla_alloc with #{args.length} arguments" unless args.length == 2
      # the slot's pointer, then the size (unsigned), which is kept in the 64-bit scratch
      push_op(args[0], ptr_wtype); e(0x21); leb_u(@vla_p)
      push_i64(args[1], false); e(0x21); leb_u(@tmp64)
      # new := stack pointer - ((bytes + 31) & -16): the header and the block, aligned to 16
      e(0x23); leb_u(0)
      e(0x20); leb_u(@tmp64); e(0x42); leb_s(31); e(0x7c)      # i64.add
      e(0x42); leb_s(-16); e(0x83)                             # i64.and
      e(0xa7); e(0x6b)                                         # i32.wrap_i64, i32.sub
      e(0x21); leb_u(@vla_sp)                                  # local.set the new stack pointer
      # trap unless the block is above the static data and did not wrap below zero
      e(0x20); leb_u(@vla_sp); e(0x41); leb_s(@mod.data_end); e(0x49)   # i32.lt_u
      e(0x20); leb_u(@vla_sp); e(0x23); leb_u(0); e(0x4b)      # i32.gt_u: above the old pointer
      e(0x72); e(0x04, 0x40); e(0x00); e(0x0b)                 # i32.or, if unreachable end
      # the header holds the old stack pointer; the stack pointer moves to the header
      e(0x20); leb_u(@vla_sp); e(0xad) if @mod.memory64
      e(0x23); leb_u(0); e(0x36); memarg
      e(0x20); leb_u(@vla_sp); e(0x24); leb_u(0)
      # the slot receives the block, the new stack pointer plus the header
      e(0x20); leb_u(@vla_p); e(0xa7) if $ptr_bytes == 8 && !@mod.memory64   # the address of the slot
      e(0x20); leb_u(@vla_sp); e(0x41); leb_s(16); e(0x6a)                  # the block
      e(0xad) if $ptr_bytes == 8                                            # i64.extend_i32_u: a pointer
      e($ptr_bytes == 8 ? 0x37 : 0x36); memarg
    else
      raise Refused, "__vla_dealloc with #{args.length} arguments" unless args.length == 1
      # the block is the slot's pointer; when it is the top of the stack, the stack pointer goes back to the old one
      push_op(args[0], ptr_wtype); e(0x21); leb_u(@vla_p)
      e(0x20); leb_u(@vla_p); e(0xa7) if $ptr_bytes == 8 && !@mod.memory64
      e($ptr_bytes == 8 ? 0x29 : 0x28); memarg                              # the block's pointer
      e(0xa7) if $ptr_bytes == 8                                            # i32.wrap_i64
      e(0x41); leb_s(16); e(0x6b)                                           # the header
      e(0x22); leb_u(@vla_sp)
      e(0x23); leb_u(0); e(0x46)                                            # i32.eq the stack pointer
      e(0x04, 0x40)
      e(0x20); leb_u(@vla_sp); e(0xad) if @mod.memory64
      e(0x28, 0x02, 0x00)                                                   # i32.load: the old stack pointer
      e(0x24); leb_u(0)
      e(0x0b)
    end
    nil
  end

  # ---- variadic functions. The va_list is the System V __va_list_tag (24 bytes): gp_offset (u32, at 0), fp_offset (u32,
  # at 4), overflow_arg_area (a pointer, at 8) and reg_save_area (a pointer, at 16). A variadic function here takes its
  # arguments only from the overflow area: vastart sets gp_offset and fp_offset to the end of the registers (48 and 176),
  # so va_arg never reads a register save area. Each argument takes an 8-byte slot of the caller's block (see call).
  def uses_va?(x)
    return false unless x.is_a?(Array)
    return true if %w[vastart vaarg].include?(head_of(x))
    x.any? { |y| uses_va?(y) }
  end

  # The address of a field of the va_list (its address is in @va_tmp): an address in the memory's form (see push_addr).
  def va_field(off)
    e(0x20); leb_u(@va_tmp)
    ptr_const(off); ptr_arith(:add) if off > 0
    e(0xa7) if $ptr_bytes == 8 && !@mod.memory64   # i32.wrap_i64: the address form, as push_addr gives it
  end

  # (vastart ADDR): the va_list at ADDR starts reading the variadic arguments (the function has an ellipsis).
  def vastart(s)
    raise Refused, "va_start in a function without variable arguments" unless @variadic
    push_op(s[1], ptr_wtype); e(0x21); leb_u(@va_tmp)
    va_field(0); e(0x41); leb_s(48); e(0x36); memarg      # gp_offset: every register is used up
    va_field(4); e(0x41); leb_s(176); e(0x36); memarg     # fp_offset: likewise
    va_field(8); e(0x20); leb_u(@va_block_local); e($ptr_bytes == 8 ? 0x37 : 0x36); memarg   # overflow_arg_area: the block
    va_field(16); ptr_const(0); e(0x37); memarg           # reg_save_area: none
  end

  # (vaarg T ADDR): the next argument of the va_list, read from the overflow area, which then moves on by 8 bytes.
  def vaarg(x)
    raise Refused, "va_arg without variable arguments" unless @variadic
    ty = parse_type(x[1])
    raise Refused, "va_arg of #{ty[0]}" unless ty[0] == "int" || ty[0] == "ptr" || ty[0] == "float"
    raise Refused, "va_arg of #{type_size(ty)} bytes (an argument is 8 bytes here)" if type_size(ty) > 8
    push_op(x[2], ptr_wtype); e(0x21); leb_u(@va_tmp)
    va_field(8); e($ptr_bytes == 8 ? 0x29 : 0x28); memarg; e(0x21); leb_u(@va_p)   # p := the overflow area
    e(0x20); leb_u(@va_p)
    e(0xa7) if $ptr_bytes == 8 && !@mod.memory64
    load_op(ty)                                            # the value, from the slot
    va_field(8); e(0x20); leb_u(@va_p); ptr_const(8); ptr_arith(:add)
    e($ptr_bytes == 8 ? 0x37 : 0x36); memarg              # the overflow area moves on: [value, address, p+8] -> [value]
    wtype(ty)
  end

  # ---- bit-fields. A bit-field lives in a storage unit of 1, 2, 4 or 8 bytes at ADDR: bit BOFF of the unit, WIDTH bits. The
  # arithmetic is on the unit as an i64: loaded zero-extended, masked, and stored back at its own size.
  def uses_bitfield?(x)
    return false unless x.is_a?(Array)
    return true if %w[bfload bfload.v bfstore bfstore.v].include?(head_of(x))
    x.any? { |y| uses_bitfield?(y) }
  end

  def load_u64_op(size)
    { 1 => 0x31, 2 => 0x33, 4 => 0x35, 8 => 0x29 }.fetch(size) { raise Refused, "bit-field unit of #{size} bytes" }
  end

  def store_u64_op(size)
    { 1 => 0x3c, 2 => 0x3d, 4 => 0x3e, 8 => 0x37 }.fetch(size) { raise Refused, "bit-field unit of #{size} bytes" }
  end

  # (bfload T UNIT ADDR BOFF WIDTH): the bits, as T (sign-extended from WIDTH when T is signed)
  def bfload(x)
    ty = parse_type(x[1])
    size = as_int(x[2].to_s)
    addr, boff, width = x[3], as_int(x[4].to_s), as_int(x[5].to_s)
    push_addr(addr)
    e(0x21); leb_u(@bf_addr)
    e(0x20); leb_u(@bf_addr); e(load_u64_op(size)); memarg
    e(0x42); leb_s(boff); e(0x88)                         # i64.shr_u
    e(0x42); leb_s(signed64((1 << width) - 1)); e(0x83)   # i64.and the mask
    if ty[2] && width < 64
      e(0x42); leb_s(64 - width); e(0x86)                 # i64.shl
      e(0x42); leb_s(64 - width); e(0x87)                 # i64.shr_s: sign-extend
    end
    e(0xa7) if wtype(ty) == :i32                         # i32.wrap_i64
    wtype(ty)
  end

  # (bfstore T UNIT ADDR BOFF WIDTH VALUE): the unit with its WIDTH bits at BOFF replaced by VALUE's, stored back
  def bfstore(s)
    size = as_int(s[2].to_s)
    addr, boff, width, val = s[3], as_int(s[4].to_s), as_int(s[5].to_s), s[6]
    mask = (1 << width) - 1
    push_addr(addr)
    e(0x21); leb_u(@bf_addr)
    e(0x20); leb_u(@bf_addr)                             # the address the unit is stored at
    e(0x20); leb_u(@bf_addr); e(load_u64_op(size)); memarg
    e(0x42); leb_s(signed64(~(mask << boff))); e(0x83)    # i64.and: the unit without the field
    w = push_op(val)
    e(0xad) if w == :i32                                 # i64.extend_i32_u
    e(0x42); leb_s(signed64(mask)); e(0x83)               # i64.and: the field's value
    e(0x42); leb_s(boff); e(0x86)                         # i64.shl
    e(0x84)                                              # i64.or
    e(store_u64_op(size)); memarg
  end

  # (cf2i T X) to a 1- or 2-byte integer: the float is truncated toward zero, and the result must be in the integer's
  # range, else the module traps (the IR's rule for cf2i: a NaN or a value that does not fit). The truncation is to i32,
  # which traps on a NaN too, and any value outside i32 is outside the narrow range as well; the range test is then on the
  # i32. A value in the range is the same as the one the 4-byte conversion gives.
  def cf2i_narrow(dst, src, operand)
    push_op(operand)
    e(0xbb) if src[1] == 4              # f64.promote_f32: the bounds are compared in double, as in the IR
    e(0xaa)                              # i32.trunc_f64_s
    e(0x21); leb_u(@cf2i_tmp)            # local.set (the value is read back below: exactly one value is left)
    if dst[2]
      lo, hi = -(1 << (dst[1] * 8 - 1)), (1 << (dst[1] * 8 - 1)) - 1
    else
      lo, hi = 0, (1 << (dst[1] * 8)) - 1
    end
    e(0x20); leb_u(@cf2i_tmp); e(0x41); leb_s(lo); e(0x48)     # the value < lo
    e(0x20); leb_u(@cf2i_tmp); e(0x41); leb_s(hi); e(0x4a)     # the value > hi
    e(0x72)                              # i32.or
    e(0x04, 0x40); e(0x00); e(0x0b)      # if unreachable end
    e(0x20); leb_u(@cf2i_tmp)
    :i32
  end

  # Whether the IR x has a float conversion to a 1- or 2-byte integer (its scratch local is then allocated).
  def uses_narrow_cf2i?(x)
    return false unless x.is_a?(Array)
    if head_of(x) == "cf2i"
      t = parse_type(x[1])
      return true if t[0] == "int" && t[1] < 4
    end
    x.any? { |y| uses_narrow_cf2i?(y) }
  end

  # An atomic builtin: [kind, operation, size] for NAME (a fence has no size), or nil.
  def atomic_builtin(name)
    return [:fence, nil, 0] if ATOMIC_FENCES.include?(name)
    m = name.match(/\A(.+)_(\d+)\z/) or return nil
    kind = ATOMIC_BUILTINS[m[1]] or return nil
    [kind[0], kind[1], m[2].to_i]
  end

  # The atomic builtin NAME called with ARGS: its wasm atomic instruction, with the address first. The threads proposal
  # needs a shared memory (--threads); the memory's alignment is the natural one (the instruction checks it). A
  # read-modify-write or a compare-and-swap yields the old value, and a load the value; a store and a fence yield none.
  def atomic_call(name, args)
    kind, op, size = atomic_builtin(name)
    if kind == :fence
      raise Refused, "atomic fence (needs --threads: the module has one memory, a fence orders nothing)" unless @mod.threads
      e(0xfe, 0x03, 0x00)                # atomic.fence
      return nil
    end
    raise Refused, "atomic #{name} (needs --threads: the memory must be shared)" unless @mod.threads
    raise Refused, "atomic #{name} of #{size} bytes (only 4 and 8)" unless [4, 8].include?(size)
    wty = size == 8 ? :i64 : :i32
    align = size == 8 ? 3 : 2
    if kind == :cas_ptr
      # (ptr, &expected, desired): load the expected value, compare-and-swap, store the old value back to expected, and the
      # result is whether the old value was the expected one. Two i32 scratch locals hold the expected and the old value.
      raise Refused, "atomic #{name} of 8 bytes (only the 4-byte form)" unless size == 4
      push_addr(args[1]); e(0x28, 0x02, 0x00); e(0x21); leb_u(@atom_a)           # expected := *&expected
      push_addr(args[0]); e(0x20); leb_u(@atom_a); push_op(args[2], :i32)
      e(0xfe, 0x48, 0x02, 0x00)                                                  # i32.atomic.rmw.cmpxchg: the old value
      e(0x21); leb_u(@atom_b)
      push_addr(args[1]); e(0x20); leb_u(@atom_b); e(0x36, 0x02, 0x00)           # *&expected := old
      e(0x20); leb_u(@atom_b); e(0x20); leb_u(@atom_a); e(0x46)                  # old == expected
      return :i32
    end
    push_addr(args[0])                   # the address: an i32 memory address
    case kind
    when :load
      e(0xfe, size == 8 ? 0x11 : 0x10)
    when :store
      push_op(args[1], wty)
      e(0xfe, size == 8 ? 0x18 : 0x17)
      e(align, 0x00); return nil
    when :rmw
      push_op(args[1], wty)
      e(0xfe, ATOMIC_RMW.fetch(op)[size == 8 ? 1 : 0])
    when :cas
      push_op(args[1], wty)
      push_op(args[2], wty)
      e(0xfe, size == 8 ? 0x49 : 0x48)
    end
    e(align, 0x00)                       # the memory argument: the natural alignment, offset 0
    wty
  end

  # ---- statements

  def stmt_list(list)
    list.each_with_index do |s, i|
      nxt = list[i + 1]
      # a loop or a switch followed by a label: the label is the break target (the IR's goto "label" leaves it)
      @pending_brk = ((head_of(s) == "loop" || head_of(s) == "switch") && head_of(nxt) == "label") ? nxt[1].to_s : nil
      stmt(s)
    end
  end

  # The label that ends a loop body: the last statement of the body, or of a block that ends it.
  def tail_label(form)
    last = form.drop(1).last
    case head_of(last)
    when "label" then last[1].to_s
    when "block" then tail_label(last)
    else nil
    end
  end

  def stmt(s)
    raise BadIR, "statement is not a form: #{form_text(s)}" unless s.is_a?(Array)
    h = head_of(s)
    case h
    when "block"
      if s[1].is_a?(String)
        # a labelled block: (block NAME stmts...), left by a jump to NAME (break NAME) at its end
        @labels << [:named, s[1]]
        e(0x02, 0x40)
        stmt_list(s.drop(2))
        e(0x0b)
        @labels.pop
      else
        stmt_list(s.drop(1))
      end
    when "let"
      info = reg_info(s[1])
      v = rval(s[3])
      raise BadIR, "let #{s[1]}: a value of wasm type #{v.inspect} for #{info[1].inspect}" if v != info[1]
      e(0x21); leb_u(info[0])
    when "set"
      info = reg_info(s[1])
      push_op(s[2], info[1])
      e(0x21); leb_u(info[0])
    when "store", "store.v"
      ty = parse_type(s[1])
      raise Refused, "store of #{ty[0]}" if wtype(ty).nil?
      mem_addr(s[2], type_size(ty))
      push_op(s[3], wtype(ty))
      store_op(ty)
    when "vastart"
      vastart(s)
    when "copy"
      # the length is a constant, or a register (an unsigned_long: llvm-to-pathb.rb's memcpy of a run-time length)
      n = run_time_length?(s[1]) ? nil : as_int(s[1])
      mem_addr(s[2], n || s[1])
      mem_addr(s[3], n || s[1])
      mem_length(s[1], n)
      e(0xfc, 0x0a, 0x00, 0x00)            # memory.copy: destination, source, length
    when "zero-fill"
      n = run_time_length?(s[1]) ? nil : as_int(s[1])
      mem_addr(s[2], n || s[1])
      e(0x41); leb_s(0)
      mem_length(s[1], n)
      e(0xfc, 0x0b, 0x00)                  # memory.fill: destination, value, length
    when "eval"
      inner = s[1]
      raise Refused, "eval of #{head_of(inner)}" unless head_of(inner) == "call"
      ret = call(inner)
      e(0x1a) if ret                        # drop the unused result
    when "if"
      push_op(s[1], :i32)
      @labels << [:if]
      e(0x04, 0x40)
      then_part = s[2]
      else_part = s[3]
      raise BadIR, "if without a then" unless head_of(then_part) == "then"
      stmt_list(then_part.drop(1))
      if else_part
        raise BadIR, "bad else" unless head_of(else_part) == "else"
        e(0x05)
        stmt_list(else_part.drop(1))
      end
      e(0x0b)
      @labels.pop
    when "switch"
      switch_stmt(s)
    when "loop"
      # (loop NAME (body ...) (step ...)): the name is optional; break NAME and continue NAME name this loop
      off = s[1].is_a?(String) ? 1 : 0
      body = s[1 + off]
      step = s[2 + off]
      raise BadIR, "loop without body" unless head_of(body) == "body"
      raise BadIR, "loop without step" unless head_of(step) == "step"
      id = @loop_n
      @loop_n += 1
      @loop_names[s[1]] = id if off == 1
      @brk[@pending_brk] = id if @pending_brk
      @pending_brk = nil
      cont = tail_label(body)
      @cont[cont] = id if cont
      @labels << [:brk, id]
      e(0x02, 0x40)                        # block: the break target
      @labels << [:loop, id]
      e(0x03, 0x40)                        # loop: the back edge
      @labels << [:cont, id]
      e(0x02, 0x40)                        # block: the continue target, just before the step
      stmt_list(body.drop(1))
      e(0x0b)
      @labels.pop
      stmt_list(step.drop(1))
      e(0x0c); leb_u(0)                    # br to the loop head
      e(0x0b)
      @labels.pop
      e(0x0b)
      @labels.pop
    when "break"
      if s[1].is_a?(String)
        # break NAME: out of the labelled block NAME, or out of the loop NAME
        if @labels.any? { |l| l[0] == :named && l[1] == s[1] }
          e(0x0c); leb_u(label_depth(:named, s[1]))
        elsif @loop_names.key?(s[1])
          e(0x0c); leb_u(label_depth(:brk, @loop_names[s[1]]))
        else
          raise Refused, "break to the unknown label #{s[1]}"
        end
      else
        e(0x0c); leb_u(label_depth(:brk, nil))
      end
    when "continue"
      if s[1].is_a?(String)
        raise Refused, "continue to the unknown loop #{s[1]}" unless @loop_names.key?(s[1])
        e(0x0c); leb_u(label_depth(:cont, @loop_names[s[1]]))
      else
        e(0x0c); leb_u(label_depth(:cont, nil))
      end
    when "goto"
      # the labels that end a loop body or follow a loop are the loop's continue and break; in a body of labels
      # (dispatch_body) a goto sets the segment to run and goes back to the dispatch; any other goto is refused
      name = s[1].to_s
      if @dispatch && @dispatch.key?(name)
        e(0x41); leb_s(@dispatch[name]); e(0x21); leb_u(@pc_local)
        e(0x0c); leb_u(label_depth(:dispatch, nil))
      elsif @cont.key?(name)
        e(0x0c); leb_u(label_depth(:cont, @cont[name]))
      elsif @brk.key?(name)
        e(0x0c); leb_u(label_depth(:brk, @brk[name]))
      else
        raise Refused, "goto \"#{name}\" (not the end of a loop body or the label after one)"
      end
    when "label"
      name = s[1].to_s
      raise Refused, "label \"#{name}\" (not the end of a loop body or the label after one)" unless @cont.key?(name) || @brk.key?(name)
    when "return"
      if s.length > 1
        raise BadIR, "return value in a void function" if @result.nil?
        push_op(s[1], @result)
      else
        raise BadIR, "return without a value in a function that returns a value" unless @result.nil?
      end
      restore_sp
      e(0x0f)
    when "loc"
      # (loc "FILE" LINE): the source position of what follows (NFCXX_IR_LOC, NFCXX_IR_SANITIZE): no code, but a
      # refusal names it (compile)
      @loc = "#{s[1]}:#{s[2]}"
    when "likely", "unlikely", "own", "dead"
      # branch hints, and what a code generator may do with a slot's stores (docs/notes/ubsan.md): no code
    when "barrier"
      # a compiler barrier: the statements keep their order, so there is no code to emit
    when "fence"
      # a memory fence: with --threads it is atomic.fence; in the single-thread module (one memory) it orders nothing
      e(0xfe, 0x03, 0x00) if @mod.threads

    when "unreachable", "trap"
      e(0x00)
    when "nonnull"
      # (nonnull P): traps when the pointer is null
      push_op(s[1])
      e($ptr_bytes == 8 ? 0x50 : 0x45)     # i64.eqz (i32.eqz under ILP32)
      e(0x04, 0x40); e(0x00); e(0x0b)      # if unreachable end
    when "bfstore", "bfstore.v"
      bfstore(s)
    when "bounds"
      # (bounds IDX N): traps unless 0 <= IDX < N. The index is compared as unsigned, so a negative one traps too.
      push_i64(s[1], false)
      e(0x21); leb_u(@tmp64)
      e(0x20); leb_u(@tmp64)
      if s[2].is_a?(String) && s[2][0] == "%"
        push_i64(s[2], false)              # a run-time limit (a variable-length array's bound)
      else
        e(0x42); leb_s(signed64(as_int(s[2])))
      end
      e(0x5a)                              # i64.ge_u
      e(0x04, 0x40); e(0x00); e(0x0b)      # if unreachable end
    when "unsupported"
      raise Refused, unsupported_text(s)
    else
      raise Refused, "statement (#{h || form_text(s)})"
    end
  end

  # ---- switch. The body's case and default markers (also inside blocks of the body) split it into arms, in order. The
  # selector picks the arm of its marker, control falls through the arms that follow, and break leaves the switch.
  # The lowering: a block E for the exit (the break target), one block per arm, nested so that arm k starts right after
  # the end of its block L_k; a compare chain that branches to an arm (br_if L_k), or to the default arm, or to E.
  # An arm that does not end in a jump falls into the next arm: the arms are laid out in order, after their blocks, so the
  # statements of arm k are followed by those of arm k+1 (C's fallthrough).
  def switch_stmt(s)
    brk_label = @pending_brk
    @pending_brk = nil
    raise BadIR, "switch form" if s.length != 3 || head_of(s[2]) != "body"
    sel = s[1]
    sel_w = op_wtype(sel)
    raise Refused, "switch on a value of wasm type #{sel_w.inspect}" unless sel_w == :i32 || sel_w == :i64
    # the arms: a marker starts a new arm when the arm before it has statements; consecutive markers share one arm
    arms = []                              # [markers, statements]
    cur = nil
    flatten_blocks(s[2].drop(1), []).each do |st|
      h = head_of(st)
      if h == "case" || h == "default"
        if cur.nil? || !cur[1].empty?
          cur = [[], []]
          arms << cur
        end
        cur[0] << st
      else
        raise Refused, "statement before the first case label of a switch (not lowered)" if cur.nil?
        cur[1] << st
      end
    end
    default_arm = nil
    seen = {}
    cases = []                             # [arm index, selector constant]
    mask = sel_w == :i32 ? 0xffffffff : 0xffffffffffffffff
    arms.each_with_index do |arm, k|
      arm[0].each do |m|
        if head_of(m) == "default"
          raise BadIR, "two default labels" unless default_arm.nil?
          default_arm = k
        else
          raise BadIR, "case label without a constant: #{form_text(m)}" unless head_of(m[1]) == "const"
          n = as_int(m[1][2].to_s) & mask
          raise BadIR, "duplicate case value #{n}" if seen.key?(n)
          seen[n] = true
          n -= mask + 1 if n > mask >> 1          # the bit pattern of the selector's width, signed
          cases << [k, n]
        end
      end
    end
    push_op(sel)
    sel_local = @next_local
    @next_local += 1
    @local_types << sel_w
    e(0x21); leb_u(sel_local)
    id = @loop_n                           # a switch takes an id from the loop counter: its break label names it
    @loop_n += 1
    @brk[brk_label] = id if brk_label
    n = arms.length
    @labels << [:brk, id]
    e(0x02, 0x40)                          # block E: the exit
    (n - 1).downto(0) do |k|
      @labels << [:arm, k]
      e(0x02, 0x40)                        # block L_k
    end
    cases.each do |k, v|
      e(0x20); leb_u(sel_local)
      if sel_w == :i32
        e(0x41); leb_s(v)
        e(0x46)                            # i32.eq
      else
        e(0x42); leb_s(v)
        e(0x51)                            # i64.eq
      end
      e(0x0d); leb_u(k)                    # br_if L_k
    end
    e(0x0c); leb_u(default_arm.nil? ? n : default_arm)   # br to the default arm, or out of the switch
    n.times do |k|
      e(0x0b)                              # end of L_k: arm k starts here
      raise BadIR, "switch labels out of order" unless @labels.pop == [:arm, k]
      stmt_list(arms[k][1])
    end
    e(0x0b)                                # end of E
    raise BadIR, "switch labels out of order" unless @labels.pop == [:brk, id]
  end

  # The statements of a list with the blocks in it expanded (a block is a sequence; the case markers may sit in one).
  def flatten_blocks(list, out)
    list.each do |s|
      if head_of(s) == "block"
        flatten_blocks(s.drop(1), out)
      else
        out << s
      end
    end
    out
  end

  # Whether a list of statements ends in a jump, so that control does not reach the statement after it.
  def ends_list?(list)
    !list.empty? && ends_jump?(list.last)
  end

  def ends_jump?(st)
    case head_of(st)
    when "break", "continue", "return", "unreachable", "trap", "goto" then true
    when "block" then ends_list?(st.drop(1))
    when "if"
      then_part = st[2]
      else_part = st[3]
      !else_part.nil? && ends_list?(then_part.drop(1)) && ends_list?(else_part.drop(1))
    else false
    end
  end

  # The IR's own marker for a node the front end did not lower, e.g. (unsupported cast): the refusal names it.
  def unsupported_text(x)
    "(" + x.map { |y| form_text(y) }.join(" ") + ")"
  end

  # The number of wasm blocks between here and the innermost entry of the kind (of the loop id, when given).
  # A body of labels and gotos (the control flow graph that llvm-to-pathb.rb writes, or a C goto) has no structured
  # form. It is lowered as a dispatch: the labels at the top level of the body split it into segments, and a loop runs
  # the segment that a local (pc) names, through a br_table into nested blocks:
  #   loop $D  block_{n-1} ... block_0  (br_table pc: 0 .. n-1)  end segment_0  end segment_1 ... end segment_{n-1}  end
  # Control falls from one segment into the next, as it falls past a label. goto L sets pc to L's segment and branches
  # to $D. The form applies when every label is at the top level and the body has no loop or switch, whose labels are
  # the structured jumps (stmt, "goto").
  def dispatch_body?(body)
    return false unless body.any? { |st| head_of(st) == "label" }
    body.all? { |st| head_of(st) == "label" || !nested_control?(st) }
  end

  def nested_control?(form)
    return false unless form.is_a?(Array)
    h = head_of(form)
    return true if h == "loop" || h == "switch" || h == "label"
    form.drop(1).any? { |c| nested_control?(c) }
  end

  def dispatch_body(body)
    segs = [[]]
    @dispatch = {}
    body.each do |st|
      if head_of(st) == "label"
        name = st[1].to_s
        raise BadIR, "label \"#{name}\" twice" if @dispatch.key?(name)
        @dispatch[name] = segs.length
        segs << []
      else
        segs.last << st
      end
    end
    @pc_local = @next_local                # wasm locals start at zero: segment 0 runs first
    @local_types << :i32
    @next_local += 1
    n = segs.length
    @labels << [:dispatch]
    e(0x03, 0x40)                          # loop $D
    n.times do
      @labels << [:seg]
      e(0x02, 0x40)
    end
    get_local(@pc_local)
    e(0x0e); leb_u(n)                      # br_table: segment j is depth j, the default is the last
    n.times { |j| leb_u(j) }
    leb_u(n - 1)
    segs.each do |seg|
      e(0x0b)
      @labels.pop
      stmt_list(seg)
    end
    e(0x0b)
    @labels.pop
  end

  def get_local(l)
    e(0x20); leb_u(l)
  end

  # A scratch i64 local of this function, the n-th (0, 1, ...), declared when first used.
  def scratch64(n)
    @scratch64 ||= []
    while @scratch64.length <= n
      @scratch64 << @next_local
      @local_types << :i64
      @next_local += 1
    end
    @scratch64[n]
  end

  # cadd csub cmul cneg: the operation, which traps when the exact result does not fit the type (signed or unsigned).
  # Narrower than 64 bits, the exact result is computed in i64 and its range is checked. At 64 bits, the wrapped
  # result is checked: add and sub by the signs (or, unsigned, by the carry), mul by dividing back (a division of
  # INT64_MIN by -1 traps by itself, and that product overflows).
  def checked_arith(h, x)
    ty = parse_type(x[1])
    raise Refused, "#{h} of a non-integer" unless ty[0] == "int" && !ty[3]
    w = wtype(ty)
    signed = ty[2]
    a, b = h == "cneg" ? [["const", x[1], "0"], x[2]] : [x[2], x[3]]
    op = { "cadd" => 0x7c, "csub" => 0x7d, "cmul" => 0x7e, "cneg" => 0x7d }[h]   # i64.add, sub, mul
    if w == :i32
      push_i64(a, signed); push_i64(b, signed)
      e(op)
      e(0x22); leb_u(@tmp64)               # local.tee
      bits = ty[1] * 8
      lo = signed ? -(1 << (bits - 1)) : 0
      hi = signed ? (1 << (bits - 1)) - 1 : (1 << bits) - 1
      e(0x42); leb_s(lo); e(0x53)          # i64.lt_s
      e(0x20); leb_u(@tmp64)
      e(0x42); leb_s(hi); e(0x55)          # i64.gt_s
      e(0x72)                              # i32.or
      e(0x04, 0x40); e(0x00); e(0x0b)      # if unreachable end
      e(0x20); leb_u(@tmp64)
      e(0xa7)                              # i32.wrap_i64: in range, so already in canonical form
      return w
    end
    ra = scratch64(0)
    rb = scratch64(1)
    push_op(a, :i64); e(0x21); leb_u(ra)
    push_op(b, :i64); e(0x21); leb_u(rb)
    e(0x20); leb_u(ra); e(0x20); leb_u(rb); e(op)
    e(0x21); leb_u(@tmp64)
    if h == "cmul"
      # a != 0 && r / a != b
      get_local(ra); e(0x50); e(0x45)       # i64.eqz, i32.eqz
      e(0x04, 0x40)
      get_local(@tmp64); get_local(ra); e(signed ? 0x7f : 0x80)   # i64.div_s / div_u
      get_local(rb); e(0x52)                # i64.ne
      e(0x04, 0x40); e(0x00); e(0x0b)
      e(0x0b)
    elsif signed
      if h == "cadd"
        get_local(ra); get_local(@tmp64); e(0x85)   # a ^ r
        get_local(rb); get_local(@tmp64); e(0x85)   # b ^ r
      else
        get_local(ra); get_local(rb); e(0x85)       # a ^ b
        get_local(ra); get_local(@tmp64); e(0x85)   # a ^ r
      end
      e(0x83)                              # i64.and
      e(0x42); leb_s(0); e(0x53)           # < 0: the sign changed the wrong way
      e(0x04, 0x40); e(0x00); e(0x0b)
    else
      if h == "cadd"
        get_local(@tmp64); get_local(ra); e(0x54)   # r <u a: a carry
      else
        get_local(ra); get_local(rb); e(0x54)       # a <u b: a borrow
      end
      e(0x04, 0x40); e(0x00); e(0x0b)
    end
    get_local(@tmp64)
    w
  end

  def label_depth(kind, id)
    depth = 0
    @labels.reverse_each do |l|
      return depth if l[0] == kind && (id.nil? || l[1] == id)
      depth += 1
    end
    raise Refused, "a jump out of the loop it is in (not supported yet)" unless id.nil?
    raise BadIR, "#{kind} outside a loop"
  end

  def restore_sp
    # asan: the frame has returned, so its shadow says so (a use after the return is reported as such)
    asan_fill(0, @frame / 8, ASAN_RETURN) if @asan && @frame > 0
    e(0x20); leb_u(@old_local)
    e(0x24); leb_u(0)                      # global.set 0: the stack pointer
  end

  # ---- the whole function

  # The function's code. A refusal names the function, and the source line of the last (loc ...) before it when the IR
  # has them: "variadic call (in main, at prog.c:6)", which the wasm explorer puts on that line of the editor.
  def compile
    compile_body
  rescue Refused => e
    raise Refused, "#{e.message} (in #{@form[1]}#{@loc ? ", at #{@loc}" : ''})"
  end

  def compile_body
    setup
    # prologue: the frame base lies below the stack pointer found on entry, aligned to 16
    e(0x23); leb_u(0)                      # global.get 0
    e(0x21); leb_u(@old_local)
    e(0x20); leb_u(@old_local)
    e(0x41); leb_s(@frame)
    e(0x6b)                                # i32.sub
    e(0x41); leb_s(-16)
    e(0x71)                                # i32.and
    e(0x21); leb_u(@fp_local)
    e(0x20); leb_u(@fp_local)
    e(0x24); leb_u(0)                      # global.set 0
    asan_poison_frame if @asan && @frame > 0
    if dispatch_body?(@body)
      dispatch_body(@body)
    else
      stmt_list(@body)
    end
    if @result.nil?
      restore_sp
    else
      e(0x00)                              # the end of a value-returning function is not reached (undefined in C++)
    end
    e(0x0b)
  end

  # The function body as a code section entry: local declarations, then the code.
  def encode
    out = []
    uleb(@local_types.length, out)
    @local_types.each { |t| out << 1 << VT[t] }
    out.concat(@code)
    out
  end
end

# ------------------------------------------------------------------ asan: the check

# asan: the body of the check, check(a, n) for an access of n bytes at a: it traps unless every granule the access
# touches is addressable. In a granule the access uses the bytes up to the last one it touches, and that count must be
# within the shadow byte's k (0 is all eight). A violation calls env.__asan_report(a, n, code) and traps: code is the
# poison code of the granule, or for a partial granule (k in 1..7, which ends an object) the code of the next granule,
# the redzone that follows the object. The function is the module's last one (after the defined functions).
#
#   if n == 0 return;  if a >= shadow_base return (the shadow, and the pages that memory.grow added after it: a host's
#   mmap for TinyGo's heap, are not checked);  last = a + n - 1;  g = a >> 3
#   loop:  s = shadow[g];  if s != 0:  end = min(last - 8g + 1, 8)
#            if !(s < 8 && end <= s): report(a, n, s >= 0x80 ? s : shadow[g + 1]); unreachable
#          g = g + 1; br_if loop while g <= last >> 3
def asan_check_body(mod)
  sh = mod.shadow_base
  rep = mod.import_index.fetch("__asan_report")
  c = []
  c.concat([0x01, 0x04, VT[:i32]])                  # locals: last, g, s, end (after the parameters a and n)
  c.concat([0x20, 1, 0x45, 0x04, 0x40, 0x0f, 0x0b]) # if n == 0: return
  c.concat([0x20, 0, 0x41]); sleb(sh, c)             # if a >= shadow_base: return (i32.ge_u)
  c.concat([0x4f, 0x04, 0x40, 0x0f, 0x0b])
  c.concat([0x20, 0, 0x20, 1, 0x6a, 0x41, 1, 0x6b, 0x21, 2])   # last = a + n - 1
  c.concat([0x20, 0, 0x41, 3, 0x76, 0x21, 3])                  # g = a >> 3
  c.concat([0x03, 0x40])                                       # loop
  c << 0x41; sleb(sh, c)
  c.concat([0x20, 3, 0x6a, 0x2d, 0, 0, 0x21, 4])               # s = shadow[g] (i32.load8_u)
  c.concat([0x20, 4, 0x04, 0x40])                              # if s != 0
  c.concat([0x20, 2, 0x20, 3, 0x41, 3, 0x74, 0x6b, 0x41, 1, 0x6a, 0x21, 5])  # end = last - 8g + 1
  c.concat([0x41, 8, 0x20, 5, 0x20, 5, 0x41, 8, 0x4b, 0x1b, 0x21, 5])        # end = min(end, 8)
  c.concat([0x20, 4, 0x41, 8, 0x49])                           # s < 8
  c.concat([0x20, 5, 0x20, 4, 0x4d, 0x71])                     # and end <= s
  c.concat([0x45, 0x04, 0x40])                                 # if not: the access is a violation
  c.concat([0x20, 0, 0x20, 1])                                 # report(a, n, code)
  c.concat([0x20, 4, 0x41]); sleb(0x80, c); c << 0x4f          # s >= 0x80 (i32.ge_u)
  c.concat([0x04, 0x7f, 0x20, 4, 0x05])                        # if (result i32) s else
  c << 0x41; sleb(sh, c)
  c.concat([0x20, 3, 0x6a, 0x2d, 0, 1])                        # shadow[g + 1] (the offset is 1)
  c.concat([0x0b])                                             # end
  c << 0x10; uleb(rep, c)                                      # call env.__asan_report
  c.concat([0x00, 0x0b])                                       # unreachable; end (the violation)
  c.concat([0x0b])                                             # end (s != 0)
  c.concat([0x20, 3, 0x41, 1, 0x6a, 0x22, 3])                  # g = g + 1
  c.concat([0x20, 2, 0x41, 3, 0x76, 0x4d, 0x0d, 0])            # br_if loop while g <= last >> 3
  c.concat([0x0b, 0x0b])                                       # end (loop); end (function)
  c
end

# asan: the shadow of the static data (see static_shadow), and the mode's imports and check function.
#
# The heap is the region [heap_base, heap_end) between the static data and the stack: heap_base is the end of the static
# data rounded up to 16, and the region is HEAP_SIZE bytes, fixed (malloc never grows it). The stack starts at the shadow
# and grows down towards the heap, with at least 64 KB of room above the heap's end, as the static data keeps room
# below the stack in the default layout. The shadow of the heap is poisoned (0xfa) from the end of the static data on, so
# an access past the last block, and the bytes not yet handed out, are reported.
def asan_setup(mod, objs)
  heap_base = (mod.data_end + 15) / 16 * 16
  heap_end = heap_base + HEAP_SIZE
  pages = [2, (heap_end + 65536 + 57343) / 57344].max
  mod.pages = pages
  mod.shadow_base = pages * 57344        # the top of the memory less a shadow of 1/8 of it: pages * 65536 * 7 / 8
  mod.stack_top = mod.shadow_base
  mod.heap_base = heap_base
  mod.heap_end = heap_end
  mod.segments += static_shadow(objs, mod.data_end, mod.shadow_base)
  mod.segments << [mod.shadow_base + mod.data_end / 8, [ASAN_HEAP_RZ] * ((heap_end - mod.data_end) / 8)]
  mod.import_of("__asan_report", [:i32, :i32, :i32], nil)
  mod.check_type = mod.type_of([:i32, :i32], nil)
  mod.check_index = 0                    # set once the imports are known (emit_module); the first pass discards its calls
  mod.alloc_index = { "malloc" => 0, "free" => 0 }   # likewise: set after the imports (emit_module)
  mod.alloc_type = {
    "malloc" => mod.type_of(*ALLOC_SIGS["malloc"]),
    "free" => mod.type_of(*ALLOC_SIGS["free"]),
  }
end

# asan: the allocator, in the module (malloc and free are its functions, and the IR's calls go to them, see Fn#call).
#
# A block is a chunk of cap + 64 bytes at c (a multiple of 16): a left redzone [c, c + 32) whose first 16 bytes hold the
# header (ASAN_H_*: c + 0 the requested size n, c + 4 cap, c + 8 the state, 0 in use or 1 freed, c + 12 the magic word
# ASAN_HEAP_MAGIC), then the payload [c + 32, c + 32 + cap) with cap a multiple of 16, then a right redzone of 32 bytes.
# The shadow of a chunk is 0xfa over the whole chunk, 0 over the n / 8 whole granules of the payload and n % 8 in the
# next one, so a block of n bytes is addressable exactly as the static objects are. The header is written by the
# allocator's own code, which is not checked.
#
# The policy is that no address is handed out twice in a run (see docs/notes/pathb-wasm.md, "AddressSanitizer"): malloc
# only bumps the pointer, and free never returns memory to it. A freed block stays freed, its granules 0xfd, for the rest
# of the run, so a stale access is reported and a second free of the same pointer finds the block freed, whatever has
# been allocated since. The heap is HEAP_SIZE bytes, fixed (no memory.grow): a request that the heap cannot hold is an
# out-of-memory error, which is reported (ASAN_OUT_OF_MEMORY, with the size requested) and traps, as libasan does when
# allocator_may_return_null is false. A malloc that returns 0 is therefore never seen under the mode.
#
# free(p): nothing for 0; a free of an address that is not the payload of a chunk (out of the heap, not 16-aligned, or
# no magic word in the header before it: an address inside a block) reports ASAN_INVALID_FREE, and a free of a block that
# is not in use (freed) reports ASAN_BAD_FREE; both trap. Otherwise the block's state is freed and its granules are 0xfd.
# The allocator's reports carry size 0 (malloc's: the size requested) and a code of 0x100 or more (see the host).
#
# The globals (see encode_module): 1 the bump pointer, the heap's next free address.
ASAN_G_BUMP = 1

# The header of a chunk (see the comment above): its fields are at these offsets from the chunk.
ASAN_H_N = 0          # the requested size
ASAN_H_CAP = 4        # the payload's capacity, a multiple of 16
ASAN_H_STATE = 8      # 0 in use, 1 freed
ASAN_H_MAGIC = 12     # ASAN_HEAP_MAGIC: a chunk's header is there (a free of an address inside a block is not)
ASAN_HEAP_MAGIC = 0x48454150
ASAN_STATE_IN_USE = 0
ASAN_STATE_FREED = 1

# The code of a memory access with an align hint of 0 and the offset: the opcode is followed by its memarg.
def asan_mem(c, op, off)
  c << op << 0x00
  uleb(off, c)
end

# asan: the report and trap of the allocator's out-of-memory error: __asan_report(n, 0, ASAN_OUT_OF_MEMORY) with the
# requested size n (the parameter 0, i64, wrapped), then unreachable.
def asan_oom(c, rep)
  c.concat([0x20, 0, 0xa7, 0x41, 0, 0x41]); sleb(ASAN_OUT_OF_MEMORY, c)
  c << 0x10; uleb(rep, c); c.concat([0x00])
end

def asan_malloc_body(mod)
  sh = mod.shadow_base
  rep = mod.import_index.fetch("__asan_report")
  c = []
  c.concat([0x01, 0x03, VT[:i32]])       # locals: 1 ni, 2 cap, 3 the chunk (after the parameter n)
  # if n > HEAP_SIZE: out of memory
  c.concat([0x20, 0, 0x42]); sleb(HEAP_SIZE, c); c.concat([0x56, 0x04, 0x40])
  asan_oom(c, rep); c.concat([0x0b])
  c.concat([0x20, 0, 0xa7, 0x21, 1])                       # ni = wrap(n)
  c.concat([0x20, 1, 0x41, 15, 0x6a, 0x41]); sleb(-16, c); c.concat([0x71, 0x21, 2])   # cap = (ni + 15) & -16
  c.concat([0x23, ASAN_G_BUMP, 0x21, 3])                   # chunk = bump
  # if the chunk does not fit below the heap's end: out of memory
  c.concat([0x20, 3, 0x20, 2, 0x6a, 0x41, 0xc0, 0x00, 0x6a, 0x41]); sleb(mod.heap_end, c)
  c.concat([0x4b, 0x04, 0x40])
  asan_oom(c, rep); c.concat([0x0b])
  c.concat([0x20, 3, 0x20, 2, 0x6a, 0x41, 0xc0, 0x00, 0x6a, 0x24, ASAN_G_BUMP])   # bump = chunk + cap + 64
  # the header: the size, the cap, state 0 (in use), the magic
  c.concat([0x20, 3, 0x20, 1]); asan_mem(c, 0x36, ASAN_H_N)
  c.concat([0x20, 3, 0x20, 2]); asan_mem(c, 0x36, ASAN_H_CAP)
  c.concat([0x20, 3, 0x41, ASAN_STATE_IN_USE]); asan_mem(c, 0x36, ASAN_H_STATE)
  c.concat([0x20, 3, 0x41]); sleb(ASAN_HEAP_MAGIC, c); asan_mem(c, 0x36, ASAN_H_MAGIC)
  # the shadow: the chunk is a redzone, then the payload's whole granules are 0 and a partial granule holds n % 8
  c.concat([0x41]); sleb(sh, c); c.concat([0x20, 3, 0x41, 3, 0x76, 0x6a])   # dst = sh + c / 8
  c.concat([0x41]); sleb(ASAN_HEAP_RZ, c)
  c.concat([0x20, 2, 0x41, 0xc0, 0x00, 0x6a, 0x41, 3, 0x76])   # len = (cap + 64) / 8
  c.concat([0xfc, 0x0b, 0x00])                             # memory.fill
  c.concat([0x41]); sleb(sh, c); c.concat([0x20, 3, 0x41, 32, 0x6a, 0x41, 3, 0x76, 0x6a])   # dst = sh + (c + 32) / 8
  c.concat([0x41, 0])
  c.concat([0x20, 1, 0x41, 3, 0x76])                       # len = n / 8
  c.concat([0xfc, 0x0b, 0x00])
  c.concat([0x20, 1, 0x41, 7, 0x71, 0x04, 0x40])           # if n % 8 != 0
  c.concat([0x41]); sleb(sh, c); c.concat([0x20, 3, 0x41, 32, 0x6a, 0x41, 3, 0x76, 0x6a])
  c.concat([0x20, 1, 0x41, 3, 0x76, 0x6a])                 # dst = sh + (c + 32) / 8 + n / 8
  c.concat([0x20, 1, 0x41, 7, 0x71])                       # value n % 8
  c.concat([0x3a, 0x00, 0x00])                             # i32.store8
  c.concat([0x0b])
  c.concat([0x20, 3, 0x41, 32, 0x6a, 0xad, 0x0b])          # return c + 32 (i64.extend_i32_u), end
  c
end

def asan_free_body(mod)
  sh = mod.shadow_base
  rep = mod.import_index.fetch("__asan_report")
  c = []
  c.concat([0x01, 0x01, VT[:i32]])       # local: 1 the chunk (after the parameter p)
  c.concat([0x20, 0, 0x50, 0x04, 0x40, 0x0f, 0x0b])        # if p == 0: return
  # an address below the first block or at or past the bump pointer: invalid
  c.concat([0x20, 0, 0x42]); sleb(mod.heap_base + 32, c); c.concat([0x54])   # p < heap_base + 32
  c.concat([0x20, 0, 0x23, ASAN_G_BUMP, 0xad, 0x5a, 0x72])                    # || p >= bump
  c.concat([0x04, 0x40])
  c.concat([0x20, 0, 0xa7, 0x41, 0, 0x41]); sleb(ASAN_INVALID_FREE, c)
  c.concat([0x10]); uleb(rep, c); c.concat([0x00, 0x0b])   # report(p, 0, ASAN_INVALID_FREE); unreachable
  c.concat([0x20, 0, 0xa7, 0x41, 32, 0x6b, 0x21, 1])       # chunk = p - 32
  # not a block's start: misaligned, its left redzone is not 0xfa, or there is no header (an address inside a block)
  c.concat([0x20, 1, 0x41, 15, 0x71])
  c.concat([0x41]); sleb(sh, c); c.concat([0x20, 1, 0x41, 3, 0x76, 0x6a, 0x2d, 0x00, 0x00])
  c.concat([0x41]); sleb(ASAN_HEAP_RZ, c); c.concat([0x47, 0x72])
  c.concat([0x20, 1]); asan_mem(c, 0x28, ASAN_H_MAGIC); c.concat([0x41]); sleb(ASAN_HEAP_MAGIC, c)
  c.concat([0x47, 0x72, 0x04, 0x40])
  c.concat([0x20, 0, 0xa7, 0x41, 0, 0x41]); sleb(ASAN_INVALID_FREE, c)
  c.concat([0x10]); uleb(rep, c); c.concat([0x00, 0x0b])
  # a block that is not in use (freed): a double free, whatever was allocated since (no address is handed out twice)
  c.concat([0x20, 1]); asan_mem(c, 0x28, ASAN_H_STATE); c.concat([0x04, 0x40])
  c.concat([0x20, 0, 0xa7, 0x41, 0, 0x41]); sleb(ASAN_BAD_FREE, c)
  c.concat([0x10]); uleb(rep, c); c.concat([0x00, 0x0b])
  # in use: the state is freed and the payload's granules are poisoned for the rest of the run
  c.concat([0x20, 1, 0x41, ASAN_STATE_FREED]); asan_mem(c, 0x36, ASAN_H_STATE)
  c.concat([0x41]); sleb(sh, c); c.concat([0x20, 1, 0x41, 32, 0x6a, 0x41, 3, 0x76, 0x6a])   # dst = sh + (c + 32) / 8
  c.concat([0x41]); sleb(ASAN_HEAP_FREED, c)
  c.concat([0x20, 1]); asan_mem(c, 0x28, ASAN_H_N); c.concat([0x41, 7, 0x6a, 0x41, 3, 0x76])   # len = (n + 7) / 8
  c.concat([0xfc, 0x0b, 0x00])
  c.concat([0x0b])                                         # end (the function)
  c
end

# ------------------------------------------------------------------ the module

# --emscripten: the exports the mode adds (encode_module). A function of the module may not take one of these names.
EMSCRIPTEN_EXPORTS = ["memory", "__indirect_function_table", "__stack_pointer", "__data_end", "__heap_base",
                      "__wasm_call_ctors", "stackSave", "stackRestore", "stackAlloc", "emscripten_stack_init",
                      "emscripten_stack_get_free", "emscripten_stack_get_base", "emscripten_stack_get_end"]

# --emscripten: the stack functions of the glue (emcc 3.1.6 calls emscripten_stack_init at start, and stackSave,
# stackRestore and stackAlloc through its wrappers). The stack is the shadow stack of global 0, growing down from
# stack_top to the end: the base is the top, the end is the lowest address the stack may reach, data_end rounded up to 16
# (the glue asserts a 4-byte-aligned end when it writes the stack cookie; the module does not check the limit, as before).
# Each entry is [name, signature, body]: the signature is [params, result], nil for none.
def emscripten_stack_fns(mod)
  stack_end = (mod.data_end + 15) / 16 * 16
  body = lambda do |locals, code|
    b = []
    locals.empty? ? b << 0x00 : (uleb(locals.length, b); locals.each { |c, t| uleb(c, b); b << VT[t] })
    code.each { |x| b << x }
    b << 0x0b
  end
  consts = lambda { |n| c = []; c << 0x41; sleb(n, c); c }   # i32.const n
  [
    ["stackSave", [[], :i32], body.call([], [0x23, 0x00])],                       # global.get 0
    ["stackRestore", [[:i32], nil], body.call([], [0x20, 0x00, 0x24, 0x00])],     # global.set 0 (local.get 0)
    ["stackAlloc", [[:i32], :i32],                                                 # sp = (sp - n) & -16; return sp
     body.call([[1, :i32]], [0x23, 0x00, 0x20, 0x00, 0x6b, 0x41, 0x70, 0x71,     # global.get 0, local.get 0, i32.sub,
                             0x22, 0x01, 0x24, 0x00, 0x20, 0x01])],              # i32.const -16, i32.and, local.tee 1, global.set 0, local.get 1
    ["emscripten_stack_init", [[], nil], body.call([], [])],
    ["emscripten_stack_get_base", [[], :i32], body.call([], consts.call(mod.stack_top))],
    ["emscripten_stack_get_end", [[], :i32], body.call([], consts.call(stack_end))],
    ["emscripten_stack_get_free", [[], :i32], body.call([], [0x23, 0x00] + consts.call(stack_end) + [0x6b])],
  ].map { |name, (params, result), b| [name, mod.type_of(params, result), b] }
end

# --emscripten: the imports the IR calls under a libc or C++ name that Emscripten's runtime provides under another
# name, as [IR name => Emscripten name]. Empty: no such pair is verified (docs/notes/pathb-wasm.md, "Emscripten",
# point 5). Emscripten's libc is linked into the module, so the libc names are not imports there at all. An entry
# is added only with a source that names both sides.
EMSCRIPTEN_IMPORT_NAMES = {}

USAGE = "usage: pathb-wasm-emit.rb [--asan] [--emscripten [--emscripten-import-memory]] [--memory64] [--threads] [--names] [FILE.ir | -] > out.wasm\n"

# --names: a "name" custom section that names the module's functions, so that an engine's stack trace (and a trap's)
# names them rather than numbering them (the wasm explorer). Without it the module is the same as before.
$names = false

# (alias NAME TARGET KIND [weak]): a second name for a function or an object. The module refers to the target instead: every
# reference to NAME (a call, an address, an access) is rewritten to TARGET, transitively, and the alias forms are dropped.
def resolve_aliases(forms)
  map = {}
  forms.each do |f|
    # an ifunc's value is what its resolver returns, not the resolver: not an alias, refused where it is used
    next unless head_of(f) == "alias" && f[3].to_s != "ifunc"
    map[f[1].to_s] = f[2].to_s
  end
  return forms if map.empty?
  resolve = lambda do |nm|
    seen = 0
    while map.key?(nm)
      nm = map[nm]
      seen += 1
      raise BadIR, "alias cycle through #{nm}" if seen > map.length
    end
    nm
  end
  rewrite = lambda do |x|
    next unless x.is_a?(Array)
    x.each_with_index do |y, i|
      if y.is_a?(IRSym) && map.key?(y.name)
        x[i] = IRSym.new(y.sig, resolve.call(y.name))
      elsif y.is_a?(Array)
        rewrite.call(y)
      end
    end
  end
  forms = forms.reject { |f| head_of(f) == "alias" && f[3].to_s != "ifunc" }
  rewrite.call(forms)
  forms
end

# Zero-cost exception tables (docs/notes/pathb-zero-cost-eh.md): nothing unwinds on this target, so a function's landing
# pads (eh-pad) never run and its exception states (eh-state, an inlined copy's markers) mean nothing; they are dropped,
# with the table header (eh-types, eh-noexcept, eh-spec). A throw is still refused where it is (its __cxa_throw call).
EH_TABLE_ITEMS = %w[eh-types eh-noexcept eh-spec eh-pad eh-spec-pad].freeze
EH_STATE_STMTS = %w[eh-state eh-inline-begin eh-inline-end eh-state-outer].freeze

def strip_eh_stmts(x)
  return x unless x.is_a?(Array)

  x.reject { |y| y.is_a?(Array) && EH_STATE_STMTS.include?(y[0]) }.map { |y| strip_eh_stmts(y) }
end

def strip_eh_tables(forms)
  forms.map do |f|
    next f unless f.is_a?(Array) && f[0] == "function"

    strip_eh_stmts(f.reject { |p| p.is_a?(Array) && EH_TABLE_ITEMS.include?(p[0]) })
  end
end

def emit_module(src, asan = false, emscripten = false, import_memory = false, memory64 = false, threads = false)
  forms = strip_eh_tables(resolve_aliases(parse_forms(tokenize(src))))
  # The data model comes from the header's (layout ...): LP64 by default, ILP32 only for --emscripten (and --emscripten
  # takes ILP32 only). The model is set before any type is read.
  sizes = {}
  forms.each do |f|
    next unless head_of(f) == "ir-module"
    f.drop(2).each do |part|
      next unless head_of(part) == "layout"
      part.drop(1).each { |item| sizes[item[0].to_s] = as_int(item[1].to_s) }
    end
  end
  model = layout_model(sizes)
  if model == :ilp32 && !emscripten
    raise Refused, "layout: ILP32 (pointer 4) is emitted with --emscripten only"
  end
  if model == :lp64 && emscripten
    raise Refused, "layout: --emscripten needs an ILP32 IR (pathb-dump --freestanding --target linux_riscv32), not LP64"
  end
  $ptr_bytes = model == :ilp32 ? 4 : 8
  $scalars = model == :ilp32 ? SCALARS_ILP32 : SCALARS
  defs = {}
  order = []
  objs = []
  forms.each do |f|
    h = head_of(f)
    if h == "ir-module"
      next
    elsif h == "function"
      name = f[1]
      raise BadIR, "function without a name" unless name.is_a?(IRStr)
      nm = name.to_s
      raise BadIR, "function #{nm} twice" if defs.key?(nm)
      defs[nm] = f
      order << nm
    elsif h == "global"
      objs << parse_global(f)
    elsif h == "data"
      begin
        objs << parse_data(f)
      rescue Refused => e
        # string data this emitter cannot lower (a wide string): refused where it is used, as an unusable global is
        o = StaticObj.new(f[1].to_s, 0, 1, nil, true)
        o.refusal = "data #{f[1]}: #{e.message}"
        objs << o
      end
    elsif h == "alias"
      raise Refused, "alias #{f[1]} of kind #{f[3]} (an ifunc's value is its resolver's result: not lowered)"
    elsif h == "declare"
      # (declare "name" (weak)): a declaration only; a call of a function the module does not define is an import
      next
    elsif h == "abi-type" || h == "x87-thunk" || h == "sycl-kernel-attr"
      # for the QBE emitter only: the C ABI shape of an aggregate passed or returned by value, and the assembly thunks of
      # long double calls. This emitter refuses such a parameter, result, argument or call where it is used (in the
      # function, with its line), not here; sycl-kernel-attr is a SYCL kernel's attributes, for the SPIR-V emitter
      next
    else
      raise Refused, "top-level form #{h || form_text(f)}"
    end
  end
  if emscripten
    order.each do |nm|
      raise Refused, "function #{nm} takes the name of an export of --emscripten" if EMSCRIPTEN_EXPORTS.include?(nm)
    end
  end
  mod = Module_.new(defs)
  # A weak function the module declares, neither defines nor calls, is null: its address is 0 (weak code tests for it)
  mod.null_funcs = weak_null_functions(forms, defs)
  # The EH cleanup of a VLA (EDG's __vla_dealloc_eh) has its address in static data, for the unwinder. A module here
  # never throws (the throw is refused), so the cleanup is never reached: its slot is null, and a call of it traps.
  mod.null_funcs |= address_taken(forms).select { |nm| VLA_EH_CLEANUPS.include?(nm) && !defs.key?(nm) }
  address_taken(forms).reject { |nm| mod.null_funcs.include?(nm) }.each_with_index { |nm, i| mod.table[nm] = i + 1 }
  mod.asan = asan
  mod.emscripten = emscripten
  mod.import_memory = import_memory || threads   # --threads: the shared memory is imported (every thread's instance gets it)
  mod.threads = threads
  mod.memory64 = memory64
  mod.ctors_type = mod.type_of([], nil) if emscripten   # __wasm_call_ctors: no params, no result
  mod.init_type = mod.type_of([], nil) if threads       # __nfcxx_init: no params, no result
  if threads
    # __nfcxx_thread_entry(slot, arg): the start routine at table slot SLOT called with ARG (a void* -> void* routine)
    mod.entry_type = mod.type_of([:i32, :i64], :i64)
    mod.call_type = mod.type_of([:i64], :i64)
    mod.indirect_calls = true                           # the table is declared and exported
  end
  mod.data_end = build_statics(mod, objs, asan)
  # the memory starts zeroed, so only the objects with a nonzero byte need a data segment
  mod.segments = objs.select { |o| o.refusal.nil? && o.bytes.any? { |b| b != 0 } }.map { |o| [o.addr, o.bytes] }
  if asan
    asan_setup(mod, objs)
  else
    # the memory: two pages (128 KB), or more when the static objects leave less than 64 KB for the stack; the stack
    # grows down from its top, above the static objects
    mod.pages = [2, (mod.data_end + 65536 + 65535) / 65536].max
    mod.stack_top = mod.pages * 65536
  end
  # The import list comes from the calls, so the first pass only collects it: the index of a defined function is not
  # known until the imports are, and the calls of the first pass are discarded.
  order.each_with_index { |nm, i| mod.defined_index[nm] = i }
  order.each { |nm| Fn.new(mod, defs[nm]).compile }
  order.each_with_index { |nm, i| mod.defined_index[nm] = mod.imports.length + i }
  # the check is the module's last function, after the defined ones; asan's malloc and free follow it
  mod.check_index = mod.imports.length + order.length if asan
  mod.alloc_index = { "malloc" => mod.check_index + 1, "free" => mod.check_index + 2 } if asan
  mod.ctors_index = mod.imports.length + order.length + (asan ? 3 : 0) if emscripten
  mod.init_index = mod.imports.length + order.length if threads
  mod.entry_index = mod.imports.length + order.length + 1 if threads
  mod.stack_fns = emscripten_stack_fns(mod) if emscripten   # after the ctors (the index of each is in encode_module)
  bodies = order.map do |nm|
    fn = Fn.new(mod, defs[nm])
    fn.compile
    [nm, fn]
  end
  encode_module(mod, bodies)
end

# The functions whose address the IR takes (&"f" anywhere but as the callee of a call), in order of first use: the
# slots of the function table. Slot 0 stays empty, so a call through a null function pointer traps.
# The weak functions the module declares (declare with weak) and does not define: their address is null, and a call of one
# traps (there is no definition to call; the C library's is not in a wasm module).
# The EH cleanup of a variable-length array: referenced by the unwinder's tables only (see emit_module).
VLA_EH_CLEANUPS = %w[__vla_dealloc_eh].freeze

def weak_null_functions(forms, defs)
  declared = forms.select { |f| head_of(f) == "declare" && f.drop(2).any? { |p| head_of(p) == "weak" } }.map { |f| f[1].to_s }
  declared.reject { |nm| defs.key?(nm) }.uniq
end

def address_taken(forms)
  names = []
  forms.each { |f| collect_addresses(f, names) }
  names
end

def collect_addresses(x, names)
  return unless x.is_a?(Array)
  x.each_with_index do |y, i|
    next if i == 2 && head_of(x) == "call"   # the callee of a direct call
    if y.is_a?(IRSym) && y.sig == "&"
      names << y.name unless names.include?(y.name)
    else
      collect_addresses(y, names)
    end
  end
end

# The function index of a slot of the table: a defined function, or one that the module calls (an import). A function
# that is neither has no index (its signature is not known), so taking its address is refused.
def table_function(mod, name)
  return mod.defined_index[name] if mod.defined_index.key?(name)
  return mod.import_index[name] if mod.import_index.key?(name)
  raise Refused, "address of the function #{name}, which the module neither defines nor calls"
end

def encode_module(mod, bodies)
  out = [0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00]
  # types
  t = []
  uleb(mod.types.length, t)
  mod.types.each do |params, result|
    t << 0x60
    uleb(params.length, t)
    params.each { |p| t << VT[p] }
    if result.nil?
      uleb(0, t)
    else
      uleb(1, t)
      t << VT[result]
    end
  end
  section(1, t, out)
  # imports: functions of the module "env", then (emscripten-import-memory) the memory env.memory, which is the last
  # entry: the function indices do not count it
  nimports = mod.imports.length + (mod.import_memory ? 1 : 0)
  unless nimports == 0
    im = []
    uleb(nimports, im)
    mod.imports.each do |name, ti|
      name = EMSCRIPTEN_IMPORT_NAMES.fetch(name, name) if mod.emscripten
      name_bytes("env", im)
      name_bytes(name, im)
      im << 0x00
      uleb(ti, im)
    end
    if mod.import_memory
      name_bytes("env", im)
      name_bytes("memory", im)
      im << 0x02                         # memory
      if mod.threads
        im << 0x03                       # limits: shared, with a maximum (a shared memory has one)
        uleb(mod.pages, im)              # minimum and maximum: the pages the layout is built on, fixed
        uleb(mod.pages, im)
      else
        im << 0x00                       # limits without a maximum: the host's memory may grow
        uleb(mod.pages, im)              # the initial size: the pages the module's layout is built on
      end
    end
    section(2, im, out)
  end
  # functions (asan: the check, then malloc and free, are the last ones; emscripten: then __wasm_call_ctors)
  fsec = []
  uleb(bodies.length + (mod.asan ? 3 : 0) + (mod.emscripten ? 1 + mod.stack_fns.length : 0) + (mod.threads ? 2 : 0), fsec)
  bodies.each { |nm, fn| uleb(fn.type_index, fsec) }
  if mod.asan
    uleb(mod.check_type, fsec)
    uleb(mod.alloc_type["malloc"], fsec)
    uleb(mod.alloc_type["free"], fsec)
  end
  uleb(mod.ctors_type, fsec) if mod.emscripten
  mod.stack_fns.each { |_, ti, _| uleb(ti, fsec) } if mod.emscripten
  uleb(mod.init_type, fsec) if mod.threads
  uleb(mod.entry_type, fsec) if mod.threads
  section(3, fsec, out)
  # the function table: slot 0 empty, then the functions whose address is taken (Module_#table). emscripten: it is
  # exported under the name the glue looks for, empty when no address is taken.
  if mod.emscripten || !mod.table.empty? || mod.indirect_calls
    tb = []
    uleb(1, tb)
    tb << 0x70 << 0x00                   # funcref, limits without a maximum
    uleb(mod.table.empty? ? 0 : mod.table.length + 1, tb)
    section(4, tb, out)
  end
  # memory: the pages were chosen with the static data (emit_module); in asan mode the top 1/8 is the shadow. With
  # --emscripten-import-memory the memory is the import above, so there is no memory section.
  unless mod.import_memory
    mem = []
    uleb(1, mem)
    mem << (mod.memory64 ? 0x04 : 0x00)  # limits: memory64 (an i64 minimum) without a maximum, or i32 without one
    uleb(mod.pages, mem)
    section(5, mem, out)
  end
  # global 0: the stack pointer, mutable i32, starts at the top of the memory (asan: below the shadow). The memory
  # addresses are i32, so the stack pointer is too, in both modes. emscripten: global 1 is __data_end (the end of the
  # static data) and global 2 is __heap_base (the top of the memory: the stack grows down from it, and a heap would
  # begin there and grow the memory with memory.grow), both immutable i32.
  gl = []
  uleb(mod.emscripten ? 3 : (mod.asan ? 2 : (mod.threads ? 2 : 1)), gl)
  gl << VT[:i32] << 0x01
  gl << 0x41
  sleb(mod.stack_top, gl)
  gl << 0x0b
  if mod.threads
    # --threads: global 1, __tls_base, a mutable i32: the base of this thread's thread-local block (the main thread's is
    # the group itself); each thread's instance sets it (see tests/wasm-threads)
    gl << VT[:i32] << 0x01 << 0x41
    sleb(mod.tls_start || 0, gl)
    gl << 0x0b
  end
  if mod.asan
    # asan: the allocator's state, a mutable i32 (see asan_malloc_body): the bump pointer starts at the heap's base
    [mod.heap_base].each do |init|
      gl << VT[:i32] << 0x01 << 0x41
      sleb(init, gl)
      gl << 0x0b
    end
  end
  if mod.emscripten
    gl << VT[:i32] << 0x00 << 0x41
    sleb(mod.data_end, gl)
    gl << 0x0b
    gl << VT[:i32] << 0x00 << 0x41
    sleb(mod.stack_top, gl)
    gl << 0x0b
  end
  section(6, gl, out)
  # exports: the memory (not with an imported one), (emscripten: the table, the globals and __wasm_call_ctors), then
  # each function under its IR name
  ex = []
  nexp = (mod.import_memory ? 0 : 1) + bodies.length
  nexp += 5 + mod.stack_fns.length if mod.emscripten
  nexp += 5 if mod.threads
  uleb(nexp, ex)
  if mod.threads
    # --threads: each thread's instance sets its own stack pointer (global 0) and its thread-local base (global 1) before it
    # runs (see tests/wasm-threads)
    name_bytes("__stack_pointer", ex)
    ex << 0x03
    uleb(0, ex)
    name_bytes("__tls_base", ex)
    ex << 0x03
    uleb(1, ex)
    # and the host calls __nfcxx_init once, on the first instance, before any thread runs (the passive data is applied there)
    name_bytes("__nfcxx_init", ex)
    ex << 0x00
    uleb(mod.init_index, ex)
    # the table, for the host's thread start (call_indirect through it), and the entry that makes the call
    name_bytes("__indirect_function_table", ex)
    ex << 0x01
    uleb(0, ex)
    name_bytes("__nfcxx_thread_entry", ex)
    ex << 0x00
    uleb(mod.entry_index, ex)
  end
  unless mod.import_memory
    name_bytes("memory", ex)
    ex << 0x02
    uleb(0, ex)
  end
  if mod.emscripten
    name_bytes("__indirect_function_table", ex)
    ex << 0x01
    uleb(0, ex)
    name_bytes("__stack_pointer", ex)
    ex << 0x03
    uleb(0, ex)
    name_bytes("__data_end", ex)
    ex << 0x03
    uleb(1, ex)
    name_bytes("__heap_base", ex)
    ex << 0x03
    uleb(2, ex)
    name_bytes("__wasm_call_ctors", ex)
    ex << 0x00
    uleb(mod.ctors_index, ex)
    mod.stack_fns.each_with_index do |(name, _, _), i|
      name_bytes(name, ex)
      ex << 0x00
      uleb(mod.ctors_index + 1 + i, ex)
    end
  end
  bodies.each_with_index do |(nm, _), i|
    raise Refused, "function name #{nm.inspect} is not ASCII (an export name must be UTF-8)" if nm.bytes.any? { |b| b >= 0x80 }
    name_bytes(nm, ex)
    ex << 0x00
    uleb(mod.imports.length + i, ex)
  end
  section(7, ex, out)
  # elements: the table's slots from 1, an active segment of function indices
  unless mod.table.empty?
    el = []
    uleb(1, el)
    el << 0x00 << 0x41 << 0x01 << 0x0b   # table 0, offset i32.const 1
    uleb(mod.table.length, el)
    mod.table.keys.each { |nm| uleb(table_function(mod, nm), el) }
    section(9, el, out)
  end
  # datacount (--threads: memory.init and data.drop in __nfcxx_init need it; the section comes before the code)
  if mod.threads
    dc = []
    uleb(mod.segments.length, dc)
    section(12, dc, out)
  end
  # code
  code = []
  uleb(bodies.length + (mod.asan ? 3 : 0) + (mod.emscripten ? 1 + mod.stack_fns.length : 0) + (mod.threads ? 2 : 0), code)
  bodies.each do |nm, fn|
    b = fn.encode
    uleb(b.length, code)
    b.each { |x| code << x }
  end
  if mod.threads
    # __nfcxx_init: memory.init of each passive segment at its address (once, by the host), then data.drop of each
    b = [0x00]                           # no locals
    mod.segments.each_with_index do |(addr, bytes), i|
      b << 0x41; sleb(addr, b)           # destination
      b << 0x41; sleb(0, b)              # source offset
      b << 0x41; sleb(bytes.length, b)   # length
      b << 0xfc << 0x08; uleb(i, b); b << 0x00   # memory.init i 0
    end
    mod.segments.each_index { |i| b << 0xfc << 0x09; uleb(i, b) }   # data.drop i
    b << 0x0b
    uleb(b.length, code)
    b.each { |x| code << x }
    # __nfcxx_thread_entry(slot, arg): call_indirect of type (i64) -> i64 through the table at SLOT, with ARG
    b = [0x00]                           # no locals
    b << 0x20; uleb(1, b)                # local.get 1: arg
    b << 0x20; uleb(0, b)                # local.get 0: slot (the table index, an i32)
    b << 0x11; uleb(mod.call_type, b); b << 0x00   # call_indirect (type) table 0
    b << 0x0b
    uleb(b.length, code)
    b.each { |x| code << x }
  end
  if mod.asan
    [asan_check_body(mod), asan_malloc_body(mod), asan_free_body(mod)].each do |b|
      uleb(b.length, code)
      b.each { |x| code << x }
    end
  end
  if mod.emscripten
    b = [0x00, 0x0b]                     # no locals, end: __wasm_call_ctors does nothing (no constructor list in the IR)
    uleb(b.length, code)
    b.each { |x| code << x }
    mod.stack_fns.each do |_, _, body|
      uleb(body.length, code)
      body.each { |x| code << x }
    end
  end
  section(10, code, out)
  # data: the segments of the static objects, each at its address (an active segment in memory 0)
  unless mod.segments.empty?
    dsec = []
    uleb(mod.segments.length, dsec)
    mod.segments.each do |addr, bytes|
      if mod.threads
        dsec << 0x01                     # passive (--threads): applied once, by __nfcxx_init, not by every thread's instance
      else
        dsec << 0x00 << (mod.memory64 ? 0x42 : 0x41)   # active, memory 0: the offset is an i64.const or an i32.const
        sleb(addr, dsec)
        dsec << 0x0b
      end
      uleb(bytes.length, dsec)
      bytes.each { |b| dsec << b }
    end
    section(11, dsec, out)
  end
  if mod.threads
    # custom section "nfcxx.threads": the memory's page count, then the thread-local group's start and size (u32,
    # little-endian). The host needs them to create the shared memory the module imports (a JS memory's limits are not
    # readable from the module) and each thread's block of the group.
    payload = name_bytes("nfcxx.threads", [])
    [mod.pages, mod.tls_start || 0, mod.tls_size || 0].pack("V3").each_byte { |b| payload << b }
    section(0, payload, out)
  end
  out.concat(name_section(mod, bodies)) if $names
  out
end

# The custom section "name" with its function names subsection (1): the imports, the defined functions, and the
# functions of the modes (asan's check and allocator).
def name_section(mod, bodies)
  names = []
  mod.imports.each_with_index { |(nm, _), i| names << [i, nm] }
  bodies.each_with_index { |(nm, _), i| names << [mod.imports.length + i, nm] }
  if mod.asan
    names << [mod.check_index, "__asan_check"] << [mod.alloc_index["malloc"], "malloc"] << [mod.alloc_index["free"], "free"]
  end
  sub = []
  uleb(names.length, sub)
  names.each { |i, nm| uleb(i, sub); name_bytes(nm, sub) }
  body = []
  name_bytes("name", body)
  body << 1
  uleb(sub.length, body)
  body.concat(sub)
  out = []
  section(0, body, out)
  out
end

# File.open is in mruby-io; the QBE emitter reads files the same way.
def read_input(path)
  File.open(path, "rb") { |f| f.read }
end

def main(argv)
  args = argv.dup
  asan = false
  emscripten = false
  import_memory = false
  memory64 = false
  threads = false
  while !args.empty? && args.first.start_with?("--")
    flag = args.shift
    if flag == "--asan"
      asan = true
    elsif flag == "--emscripten"
      emscripten = true
    elsif flag == "--emscripten-import-memory"
      import_memory = true
    elsif flag == "--memory64"
      memory64 = true
    elsif flag == "--threads"
      threads = true
    elsif flag == "--names"
      $names = true
    else
      $stderr.write(USAGE)
      return 1
    end
  end
  if args.length > 1
    $stderr.write(USAGE)
    return 1
  end
  if asan && emscripten
    $stderr.write("error: --asan and --emscripten are not combined (the shadow would sit where the heap begins)\n")
    return 1
  end
  if memory64 && (asan || emscripten)
    $stderr.write("error: --memory64 is not combined with --asan or --emscripten (their shadow and runtime are i32)\n")
    return 1
  end
  if import_memory && !emscripten
    $stderr.write("error: --emscripten-import-memory needs --emscripten\n")
    return 1
  end
  if threads && (asan || emscripten || memory64)
    $stderr.write("error: --threads is not combined with --asan, --emscripten or --memory64 (their runtime is single-threaded)\n")
    return 1
  end
  src = (args.empty? || args[0] == "-") ? $stdin.read : read_input(args[0])
  begin
    bytes = emit_module(src, asan, emscripten, import_memory, memory64, threads)
  rescue Refused => e
    $stderr.write("refused: #{e.message}\n")
    return 3
  rescue BadIR => e
    $stderr.write("error: #{e.message}\n")
    return 1
  end
  $stdout.write(bytes.pack("C*"))
  0
end

rc = main(ARGV)
exit(rc) if rc != 0
