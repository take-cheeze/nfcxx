# The HVX target of scripts/uopgen: each vector form the Hexagon renderer emits, as data (docs/notes/npu-formalization.md, "Plan").
#
# A form is one UOp op at given dtypes (`op`, `out`, `ins`), the C it is rendered as (`c`: %0, %1, %2 are the operands' vector
# expressions, in order), and its meaning on one lane (`sem`, in Ruby). Lanes hold int32 values; a bool is a mask lane, -1 for true and 0
# for false. render.rb looks the forms up here: a node whose op and dtypes have no form keeps its loop nest scalar.
#
# `sem` is checked twice (tests/uop/test_hexagon.cpp, target_forms; `uopgen.rb --describe-target=hexagon` writes the cases):
#   - against the interpreter (evaluate_array), which defines what the op means;
#   - against the compiled C, on the host and under qemu-hexagon, which is what runs.
# So a new form is a line here, and a wrong `c` or a wrong `sem` fails a test before any program uses it.
module UopGen
  module HVX
    Form = Struct.new(:op, :out, :ins, :c, :sem)

    WRAP = ->(x) { ((x + 2**31) % 2**32) - 2**31 }
    MASK = ->(b) { b ? -1 : 0 }
    I = "int32"
    B = "bool"

    FORMS = [
      Form.new("ADD", I, [I, I], "nfc_vadd(%0, %1)", ->(a, b) { WRAP[a + b] }),
      Form.new("SUB", I, [I, I], "nfc_vsub(%0, %1)", ->(a, b) { WRAP[a - b] }),
      Form.new("MUL", I, [I, I], "nfc_vmul(%0, %1)", ->(a, b) { WRAP[a * b] }),
      Form.new("MAX", I, [I, I], "nfc_vmax(%0, %1)", ->(a, b) { [a, b].max }),
      Form.new("NEG", I, [I], "nfc_vneg(%0)", ->(a) { WRAP[-a] }),
      Form.new("AND", I, [I, I], "(%0 & %1)", ->(a, b) { a & b }),
      Form.new("OR", I, [I, I], "(%0 | %1)", ->(a, b) { a | b }),
      Form.new("XOR", I, [I, I], "(%0 ^ %1)", ->(a, b) { a ^ b }),
      Form.new("WHERE", I, [B, I, I], "nfc_vsel(%0, %1, %2)", ->(c, a, b) { c.zero? ? b : a }),
      Form.new("CAST", I, [I], "%0", ->(a) { a }),
      Form.new("CAST", I, [B], "nfc_vneg(%0)", ->(m) { -m }),   # -1/0 -> 1/0
      Form.new("CMPLT", B, [I, I], "nfc_vlt(%0, %1)", ->(a, b) { MASK[a < b] }),
      Form.new("CMPNE", B, [I, I], "nfc_vne(%0, %1)", ->(a, b) { MASK[a != b] }),
      Form.new("AND", B, [B, B], "(%0 & %1)", ->(a, b) { a & b }),
      Form.new("OR", B, [B, B], "(%0 | %1)", ->(a, b) { a | b }),
      Form.new("XOR", B, [B, B], "(%0 ^ %1)", ->(a, b) { a ^ b }),
      Form.new("WHERE", B, [B, B, B], "nfc_vsel(%0, %1, %2)", ->(c, a, b) { c.zero? ? b : a }),
      Form.new("CAST", B, [I], "nfc_vne(%0, nfc_vsplat(0))", ->(a) { MASK[a != 0] }),
    ].freeze

    def self.form(op, out, ins) = FORMS.find { |f| f.op == op && f.out == out && f.ins == ins }

    # The C of form f with the operands' expressions.
    def self.render(f, args) = f.c.gsub(/%(\d)/) { args[Regexp.last_match(1).to_i] }

    # The definitions the forms call (and the loads, stores and splats render.rb emits around them).
    PRELUDE = <<~'C'
      typedef int32_t nfc_vi32 __attribute__((vector_size(128)));
      typedef uint32_t nfc_vu32 __attribute__((vector_size(128)));
      static inline nfc_vi32 nfc_vld(const int32_t* p) { nfc_vi32 v; __builtin_memcpy(&v, p, sizeof v); return v; }
      static inline void nfc_vst(int32_t* p, nfc_vi32 v) { __builtin_memcpy(p, &v, sizeof v); }
      static inline nfc_vi32 nfc_vsplat(int32_t x) { nfc_vi32 v = {0}; return v + x; }
      static inline nfc_vi32 nfc_vadd(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)((nfc_vu32)a + (nfc_vu32)b); }
      static inline nfc_vi32 nfc_vsub(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)((nfc_vu32)a - (nfc_vu32)b); }
      static inline nfc_vi32 nfc_vmul(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)((nfc_vu32)a * (nfc_vu32)b); }
      static inline nfc_vi32 nfc_vneg(nfc_vi32 a) { return (nfc_vi32)(-(nfc_vu32)a); }
      static inline nfc_vi32 nfc_vsel(nfc_vi32 m, nfc_vi32 a, nfc_vi32 b) { return (a & m) | (b & ~m); }
      static inline nfc_vi32 nfc_vlt(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)(a < b); }
      static inline nfc_vi32 nfc_vne(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)(a != b); }
      #if defined(__HVX__) && __HVX_LENGTH__ == 128
      static inline nfc_vi32 nfc_vmax(nfc_vi32 a, nfc_vi32 b) { return __builtin_HEXAGON_V6_vmaxw_128B(a, b); }
      #else
      static inline nfc_vi32 nfc_vmax(nfc_vi32 a, nfc_vi32 b) { return nfc_vsel(nfc_vlt(b, a), a, b); }
      #endif
    C

    # l2fetch (render.rb's prefetch option): a 2-D block of `rows` lines of 128 bytes. A hint: it changes no value, and it is a no-op off
    # Hexagon and under qemu (which has no cache).
    PREFETCH = <<~'C'
      #if defined(__hexagon__)
      static inline void nfc_l2fetch(const void* p, uint32_t bytes) {
        uint32_t rows = (bytes + 127) / 128;
        if (rows > 65535) rows = 65535;
        __builtin_HEXAGON_Y5_l2fetch((void*)p, (long long)(((unsigned long long)128 << 32) | ((unsigned long long)128 << 16) | rows));
      }
      #else
      static inline void nfc_l2fetch(const void* p, uint32_t bytes) { (void)p; (void)bytes; }
      #endif
    C

    EDGES = [0, 1, -1, 2, -2, 31, 32, 33, 0x7fff, 0x8000, -0x8000, 0xffff, 0x10000, 0x7ffffffe, 0x7fffffff, -0x80000000, -0x7fffffff].freeze

    # Operand lanes for the checks: for an int32 operand, the edge values against each other and random values; for a mask, -1 and 0.
    # Returns one array of lanes per operand, `vectors` * 32 lanes each.
    def self.cases(f, vectors: 10, seed: 1)
      rng = Random.new(seed + FORMS.index(f))
      n = vectors * 32
      f.ins.each_with_index.map do |dt, k|
        (0...n).map do |i|
          if dt == B then rng.rand(2).zero? ? 0 : -1
          elsif i < EDGES.size**2 && k < 2 then EDGES[k.zero? ? i / EDGES.size % EDGES.size : i % EDGES.size]
          else rng.rand(2**32) - 2**31
          end
        end
      end
    end
  end
end
