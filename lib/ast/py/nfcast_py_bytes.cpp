// nfcast-py compiled bytecode images (docs/notes/nfcast-py.md, "Bytecode images"): State::compile_to_bytes writes one,
// State::exec_bytes checks and runs it.
//
// Layout, little-endian: the header "NFPY", the format version, the opcode count, two zero bytes, the payload size (u32)
// and its FNV-1a 64 checksum (u64); then the payload, the module's code object. A code object is its counts and flags,
// its strings, instructions, lines, constants (tagged; nested code objects and tuples recurse), name tables, cell2arg and
// exception table. Quickening state is not written: an image always starts generic.
#include <cstring>

#include "nfcast_py_impl.hpp"

namespace nfcast {
namespace py {

namespace {

const std::uint8_t kMagic[4] = {'N', 'F', 'P', 'Y'};
const std::uint8_t kVersion = 1;
const std::size_t kHeader = 20;
const int kMaxNest = 200;  // code objects and tuples inside one another

enum ConstTag : std::uint8_t { CT_NONE, CT_FALSE, CT_TRUE, CT_INT, CT_FLOAT, CT_STR, CT_CODE, CT_TUPLE, CT_BIG };

std::uint64_t fnv1a64(const std::uint8_t* p, std::size_t n) {
  std::uint64_t h = 0xcbf29ce484222325ull;
  for (std::size_t k = 0; k < n; k++) {
    h ^= p[k];
    h *= 0x100000001b3ull;
  }
  return h;
}

struct Writer {
  std::vector<std::uint8_t> out;
  void u8(std::uint8_t v) { out.push_back(v); }
  void u32(std::uint32_t v) {
    for (int k = 0; k < 4; k++) out.push_back(static_cast<std::uint8_t>(v >> (8 * k)));
  }
  void u64(std::uint64_t v) {
    for (int k = 0; k < 8; k++) out.push_back(static_cast<std::uint8_t>(v >> (8 * k)));
  }
  void i32(std::int32_t v) { u32(static_cast<std::uint32_t>(v)); }
  void str(const Str* s) {
    u32(static_cast<std::uint32_t>(s->s.size()));
    out.insert(out.end(), s->s.begin(), s->s.end());
  }
  void strs(const std::vector<Str*>& v) {
    u32(static_cast<std::uint32_t>(v.size()));
    for (Str* s : v) str(s);
  }
  void value(Value v) {
    switch (v.t) {
      case T_NULL:
      case T_NONE: u8(CT_NONE); return;
      case T_BOOL: u8(v.i ? CT_TRUE : CT_FALSE); return;
      case T_INT:
        u8(CT_INT);
        u64(static_cast<std::uint64_t>(v.i));
        return;
      case T_FLOAT: {
        std::uint64_t bits;
        std::memcpy(&bits, &v.d, sizeof bits);
        u8(CT_FLOAT);
        u64(bits);
        return;
      }
      case T_OBJ: break;
    }
    if (v.o->kind == K_STR) {
      u8(CT_STR);
      str(as_str(v));
    } else if (v.o->kind == K_BIG) {
      Big* bg = static_cast<Big*>(v.o);
      u8(CT_BIG);
      u8(bg->neg ? 1 : 0);
      u32(static_cast<std::uint32_t>(bg->limbs.size()));
      for (std::uint32_t limb : bg->limbs) u32(limb);
    } else if (v.o->kind == K_CODE) {
      u8(CT_CODE);
      code(static_cast<Code*>(v.o));
    } else {  // the compiler's constant tuples (keyword names)
      u8(CT_TUPLE);
      const std::vector<Value>& xs = static_cast<Tuple*>(v.o)->v;
      u32(static_cast<std::uint32_t>(xs.size()));
      for (Value x : xs) value(x);
    }
  }
  void code(const Code* c) {
    u32(static_cast<std::uint32_t>(c->argcount));
    u32(static_cast<std::uint32_t>(c->kwonlycount));
    u32(c->flags);
    u32(static_cast<std::uint32_t>(c->stacksize));
    i32(c->firstline);
    str(c->name);
    str(c->qualname);
    str(c->filename);
    u32(static_cast<std::uint32_t>(c->code.size()));
    for (const Instr& in : c->code) {
      u8(in.op);
      i32(in.arg);
    }
    for (std::int32_t l : c->lines) i32(l);
    u32(static_cast<std::uint32_t>(c->consts.size()));
    for (Value v : c->consts) value(v);
    strs(c->names);
    strs(c->varnames);
    strs(c->cellvars);
    strs(c->freevars);
    for (std::int32_t a : c->cell2arg) i32(a);
    u32(static_cast<std::uint32_t>(c->excs.size()));
    for (const ExcEntry& e : c->excs) {
      i32(e.start);
      i32(e.end);
      i32(e.handler);
      i32(e.depth);
    }
  }
};

// Reads and checks an image. Every count is bounded by the bytes left before anything is sized from it, and every index
// an instruction or the exception table holds is checked against its table, so a damaged image is refused, not run.
struct Reader {
  StateImpl* I;
  const std::uint8_t* p;
  const std::uint8_t* end;
  std::string err;

  bool fail(const char* why) {
    if (err.empty()) err = why;
    return false;
  }
  bool need(std::size_t n) { return static_cast<std::size_t>(end - p) >= n || fail("truncated"); }
  bool u8(std::uint8_t& v) {
    if (!need(1)) return false;
    v = *p++;
    return true;
  }
  bool u32(std::uint32_t& v) {
    if (!need(4)) return false;
    v = 0;
    for (int k = 0; k < 4; k++) v |= static_cast<std::uint32_t>(p[k]) << (8 * k);
    p += 4;
    return true;
  }
  bool u64(std::uint64_t& v) {
    if (!need(8)) return false;
    v = 0;
    for (int k = 0; k < 8; k++) v |= static_cast<std::uint64_t>(p[k]) << (8 * k);
    p += 8;
    return true;
  }
  bool i32(std::int32_t& v) {
    std::uint32_t u;
    if (!u32(u)) return false;
    v = static_cast<std::int32_t>(u);
    return true;
  }
  // A count of items of at least MIN_BYTES each.
  bool count(std::uint32_t& n, std::size_t min_bytes) {
    if (!u32(n)) return false;
    return n <= static_cast<std::size_t>(end - p) / min_bytes || fail("count past the end");
  }
  bool str(Str*& s) {
    std::uint32_t n;
    if (!count(n, 1)) return false;
    // interned, as the compiler makes them: names are compared by identity
    s = I->intern(std::string_view(reinterpret_cast<const char*>(p), n));
    p += n;
    return true;
  }
  bool strs(std::vector<Str*>& v) {
    std::uint32_t n;
    if (!count(n, 4)) return false;
    v.resize(n);
    for (Str*& s : v)
      if (!str(s)) return false;
    return true;
  }
  bool value(Value& v, int nest) {
    std::uint8_t tag;
    if (!u8(tag)) return false;
    switch (tag) {
      case CT_NONE: v = Value(); return true;
      case CT_FALSE:
      case CT_TRUE: v = Value::boolean(tag == CT_TRUE); return true;
      case CT_INT: {
        std::uint64_t u;
        if (!u64(u)) return false;
        v = Value::integer(static_cast<std::int64_t>(u));
        return true;
      }
      case CT_FLOAT: {
        std::uint64_t u;
        if (!u64(u)) return false;
        double d;
        std::memcpy(&d, &u, sizeof d);
        v = Value::number(d);
        return true;
      }
      case CT_STR: {
        Str* s;
        if (!str(s)) return false;
        v = vobj(s);
        return true;
      }
      case CT_CODE: {
        Code* c;
        if (!code(c, nest + 1)) return false;
        v = vobj(c);
        return true;
      }
      case CT_BIG: {
        std::uint8_t neg;
        if (!u8(neg)) return false;
        std::uint32_t n;
        if (!count(n, 4)) return false;
        std::vector<std::uint32_t> limbs(n);
        for (std::uint32_t& limb : limbs)
          if (!u32(limb)) return false;
        v = make_big(I, neg != 0, std::move(limbs));
        return true;
      }
      case CT_TUPLE: {
        if (nest >= kMaxNest) return fail("nested too deep");
        std::uint32_t n;
        if (!count(n, 1)) return false;
        Tuple* t = I->new_tuple();
        t->v.resize(n);
        for (Value& x : t->v)
          if (!value(x, nest + 1)) return false;
        v = vobj(t);
        return true;
      }
    }
    return fail("unknown constant");
  }
  bool code(Code*& out, int nest) {
    if (nest >= kMaxNest) return fail("nested too deep");
    Code* c = I->alloc<Code>(K_CODE);
    out = c;
    std::uint32_t argc, kwonly, flags, stack, ninstr;
    std::int32_t firstline;
    if (!u32(argc) || !u32(kwonly) || !u32(flags) || !u32(stack) || !i32(firstline)) return false;
    if (!str(c->name) || !str(c->qualname) || !str(c->filename)) return false;
    if (!count(ninstr, 9)) return false;  // op and arg, then a line
    if (ninstr == 0) return fail("empty code");
    c->code.resize(ninstr);
    for (Instr& in : c->code) {
      in.aux = 0;
      in.cache = 0;
      if (!u8(in.op) || !i32(in.arg)) return false;
    }
    c->lines.resize(ninstr);
    for (std::int32_t& l : c->lines)
      if (!i32(l)) return false;
    std::uint32_t n;
    if (!count(n, 1)) return false;
    c->consts.resize(n);
    for (Value& v : c->consts)
      if (!value(v, nest)) return false;
    if (!strs(c->names) || !strs(c->varnames) || !strs(c->cellvars) || !strs(c->freevars)) return false;
    c->cell2arg.resize(c->cellvars.size());
    for (std::int32_t& a : c->cell2arg)
      if (!i32(a)) return false;
    if (!count(n, 16)) return false;
    c->excs.resize(n);
    for (ExcEntry& e : c->excs)
      if (!i32(e.start) || !i32(e.end) || !i32(e.handler) || !i32(e.depth)) return false;
    if (flags & ~static_cast<std::uint32_t>(CO_VARARGS | CO_VARKW | CO_GENERATOR | CO_NAMES)) return fail("unknown flags");
    std::uint64_t params = std::uint64_t(argc) + kwonly + ((flags & CO_VARARGS) ? 1 : 0) + ((flags & CO_VARKW) ? 1 : 0);
    if (params > c->varnames.size()) return fail("more parameters than locals");
    if (stack > (1u << 20)) return fail("stack too large");
    c->argcount = static_cast<int>(argc);
    c->kwonlycount = static_cast<int>(kwonly);
    c->flags = flags;
    c->stacksize = static_cast<int>(stack);
    c->firstline = firstline;
    for (std::int32_t a : c->cell2arg)
      if (a < -1 || a >= static_cast<std::int64_t>(c->varnames.size())) return fail("bad cell argument");
    return check(c);
  }
  bool check(Code* c) {
    const std::int64_t ninstr = static_cast<std::int64_t>(c->code.size()), nconst = static_cast<std::int64_t>(c->consts.size()),
                       nnames = static_cast<std::int64_t>(c->names.size()), nlocal = static_cast<std::int64_t>(c->varnames.size()),
                       ncell = static_cast<std::int64_t>(c->cellvars.size() + c->freevars.size()), nstack = c->stacksize;
    auto in_range = [](std::int64_t v, std::int64_t n) { return v >= 0 && v < n; };
    for (const Instr& in : c->code) {
      std::int64_t a = in.arg;
      bool ok = true;
      switch (in.op) {
        case LOAD_CONST: ok = in_range(a, nconst); break;
        case LOAD_FAST:
        case STORE_FAST:
        case DELETE_FAST: ok = in_range(a, nlocal); break;
        case LOAD_DEREF:
        case STORE_DEREF:
        case DELETE_DEREF:
        case LOAD_CLOSURE: ok = in_range(a, ncell); break;
        case LOAD_CLASSDEREF: ok = in_range(a >> 16, nnames) && in_range(a & 0xffff, ncell); break;
        case LOAD_GLOBAL:
        case STORE_GLOBAL:
        case DELETE_GLOBAL:
        case LOAD_NAME:
        case STORE_NAME:
        case DELETE_NAME:
        case LOAD_ATTR:
        case STORE_ATTR:
        case DELETE_ATTR:
        case IMPORT_NAME: ok = in_range(a, nnames); break;
        case JUMP:
        case POP_JUMP_IF_FALSE:
        case POP_JUMP_IF_TRUE:
        case JUMP_IF_FALSE_OR_POP:
        case JUMP_IF_TRUE_OR_POP:
        case FOR_ITER:
        case SEND: ok = in_range(a, ninstr); break;
        case BINARY_OP:
        case INPLACE_OP: ok = in_range(a, B_MATMUL + 1); break;
        case COMPARE_OP: ok = in_range(a, C_ISNOT + 1); break;
        // operands counted on the stack: within the frame's stack
        case COPY:
        case SWAP:
        case LIST_APPEND:
        case SET_ADD:
        case MAP_ADD:
        case LIST_EXTEND:
        case SET_UPDATE:
        case DICT_UPDATE:
        case DICT_MERGE: ok = a >= 1 && a <= nstack; break;
        case BUILD_LIST:
        case BUILD_TUPLE:
        case BUILD_SET:
        case BUILD_SLICE:
        case BUILD_STRING:
        case UNPACK_SEQUENCE:
        case CALL:
        case CALL_KW:
        case RAISE_VARARGS: ok = a >= 0 && a <= nstack; break;
        case BUILD_MAP: ok = a >= 0 && 2 * a <= nstack; break;
        case UNPACK_EX: ok = a >= 0 && (a & 0xff) + (a >> 8) < nstack; break;
        case MAKE_FUNCTION: ok = a >= 0 && a <= 7; break;
        default: ok = in.op < NUM_OPS; break;
      }
      if (!ok) return fail(in.op < NUM_OPS ? "operand out of range" : "unknown opcode");
    }
    for (const ExcEntry& e : c->excs)
      if (e.start < 0 || e.start >= e.end || e.end > ninstr || !in_range(e.handler, ninstr) || e.depth < 0 || e.depth >= nstack)
        return fail("bad exception table");
    return true;
  }
};

}  // namespace

std::vector<std::uint8_t> State::compile_to_bytes(std::string_view src, std::string_view filename, Result* error) {
  std::string err;
  int line = 0;
  Code* c = I->compile(src, filename, M_EXEC, err, line);
  if (!c) {
    if (error) {
      *error = Result();
      error->status = Result::Error;
      error->exc_type = "SyntaxError";
      error->message = err;
      error->traceback.push_back("File \"" + std::string(filename) + "\", line " + std::to_string(line));
    }
    return {};
  }
  Writer w;
  w.out.assign(kHeader, 0);
  w.code(c);
  std::size_t size = w.out.size() - kHeader;
  std::uint64_t sum = fnv1a64(w.out.data() + kHeader, size);
  Writer h;
  for (std::uint8_t b : kMagic) h.u8(b);
  h.u8(kVersion);
  h.u8(NUM_OPS);
  h.u8(0);
  h.u8(0);
  h.u32(static_cast<std::uint32_t>(size));
  h.u64(sum);
  std::memcpy(w.out.data(), h.out.data(), kHeader);
  return w.out;
}

static Result refuse(const std::string& why) {
  Result r;
  r.status = Result::Error;
  r.exc_type = "ValueError";
  r.message = "bad bytecode image: " + why;
  return r;
}

// The module code of an image, or null with WHY set.
static Code* load(StateImpl* I, const std::uint8_t* data, std::size_t size, std::string& why) {
  if (!data || size < kHeader || std::memcmp(data, kMagic, 4) != 0) {
    why = "not an nfcast-py image";
    return nullptr;
  }
  if (data[4] != kVersion || data[5] != NUM_OPS) {
    why = "made by another version";
    return nullptr;
  }
  Reader hr{I, data + 8, data + kHeader, {}};
  std::uint32_t payload;
  std::uint64_t sum;
  hr.u32(payload);
  hr.u64(sum);
  if (data[6] != 0 || data[7] != 0 || payload != size - kHeader) {
    why = "wrong size";
    return nullptr;
  }
  if (fnv1a64(data + kHeader, payload) != sum) {
    why = "checksum mismatch";
    return nullptr;
  }
  // No collection runs while it loads (only the evaluator's safe points collect), so the half-built code objects need no
  // root; a refused image's are garbage for the next collection.
  Reader r{I, data + kHeader, data + size, {}};
  Code* c = nullptr;
  if (!r.code(c, 0)) {
    why = r.err;
    return nullptr;
  }
  if (r.p != r.end) {
    why = "trailing bytes";
    return nullptr;
  }
  if (c->argcount || c->kwonlycount || (c->flags & (CO_VARARGS | CO_VARKW | CO_GENERATOR)) || !c->freevars.empty()) {
    why = "not a module";
    return nullptr;
  }
  return c;
}

Result State::exec_bytes(const std::uint8_t* data, std::size_t size) {
  std::string why;
  Code* c = load(I, data, size, why);
  return c ? I->run_code(c) : refuse(why);
}

Result State::check_bytes(const std::uint8_t* data, std::size_t size) {
  std::string why;
  return load(I, data, size, why) ? Result() : refuse(why);
}

}  // namespace py
}  // namespace nfcast
