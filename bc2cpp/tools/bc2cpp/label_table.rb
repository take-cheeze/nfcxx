# frozen_string_literal: true

require 'stringio'
require_relative 'presym_spelling'
require_relative 'symbol_cache'

# COMPACT_LABELS: a declaration-check or guard-violation site's "Owner#name..." label is a row of a per-gem table (owner
# and tail as shared strings, the name as its presym id) instead of a string per method. The `_at` helpers rebuild the
# text and call the string form, so the message and the log line are the same bytes; a label that does not parse keeps
# its string. A real gem build compacts, a fixture and the proof's generation do not; BC2CPP_COMPACT_LABELS=1/0 forces.
module LabelTable
  AT = "/* BC2CPP_LABEL_TABLE */\n"
  DECLARED_3 = /\bbc2cpp_declared_(return|keyword|ivar)_violation\(M, ([^;"\n]*?), "((?:[^"\\\n]|\\.)*)", "((?:[^"\\\n]|\\.)*)"\)/
  # The outlined slow-path variants (bc2cpp.rb): Integer accepts a Bignum, nil_ok accepts nil.
  DECLARED_IVAR_SLOW = /\bbc2cpp_declared_ivar_(int|int_nil|nil)_violation\(M, ([^;"\n]*?), "((?:[^"\\\n]|\\.)*)", "((?:[^"\\\n]|\\.)*)"\)/
  DECLARED_PARAM = /\bbc2cpp_declared_param_violation\(M, ([^;"\n]*?), "((?:[^"\\\n]|\\.)*)", (\d+), "((?:[^"\\\n]|\\.)*)"\)/
  GUARD = /\bbc2cpp_guard_violation\(M, ([^;"\n]*?), (\d+), "((?:[^"\\\n]|\\.)*)", /
  OWNER = /\A[A-Z][A-Za-z0-9_]*(?:::[A-Z][A-Za-z0-9_]*)*(?:\.singleton)?\z/
  TAIL = /\A(?:[ \[][^"\\]*)?\z/
  # The name field's flag for a name presym cannot spell: the low 15 bits index bc2cpp_label_texts.
  TEXT_NAME = 0x8000

  module_function

  # +real+: the run is a real gem build.
  def enabled?(real, env = ENV)
    case env['BC2CPP_COMPACT_LABELS']
    when '1' then true
    when '0' then false
    else real
    end
  end

  # [owner, name, tail] of a label, or nil: the longest name prefix presym can spell whose rest is a tail.
  def parse(label)
    owner, rest = label.split('#', 2)
    return nil unless rest && owner.match?(OWNER)

    rest.size.downto(1) do |n|
      name = rest[0, n]
      tail = rest[n..]
      return [owner, name, tail] if PresymSpelling.symbol(name) && tail.match?(TAIL)
    end
    nil
  end

  # The table a rewrite fills: texts (owners, tails, names without a presym) and rows, each once.
  class Table
    attr_reader :texts, :rows

    def initialize
      @texts = ['']
      @text_index = { '' => 0 }
      @rows = []
      @row_index = {}
      @guard = false
    end

    def guard_used! = @guard = true
    def guard_used? = @guard

    def text(str)
      @text_index[str] ||= (@texts << str).size - 1
    end

    # The row of `label`, or nil when it does not parse.
    def row(label)
      parsed = LabelTable.parse(label)
      return nil unless parsed

      owner, name, tail = parsed
      field = SymbolCache.presym_macro("\"#{name}\"")
      unless field
        index = text(name)
        return nil if index >= TEXT_NAME

        field = "0x8000u | #{index}u" # TEXT_NAME
      end
      entry = [text(owner), field, text(tail)]
      @row_index[entry] ||= (@rows << entry).size - 1
    end
  end

  # `text` with the label of every violation site after AT a table row, and AT replaced by the table and its helpers.
  def rewrite(text, enabled)
    at = text.index(AT)
    return text unless at
    return text.sub(AT, '') unless enabled

    head = text[0...at]
    body = text[(at + AT.size)..]
    table = Table.new
    body = body.gsub(DECLARED_3) do
      kind, value, label, declared = Regexp.last_match.captures
      row = table.row(label)
      row ? "bc2cpp_declared_#{kind}_violation_at(M, #{value}, #{row}, #{table.text(declared)})" : Regexp.last_match(0)
    end
    body = body.gsub(DECLARED_IVAR_SLOW) do
      kind, value, label, declared = Regexp.last_match.captures
      row = table.row(label)
      row ? "bc2cpp_declared_ivar_#{kind}_violation_at(M, #{value}, #{row}, #{table.text(declared)})" : Regexp.last_match(0)
    end
    body = body.gsub(DECLARED_PARAM) do
      value, label, pos, declared = Regexp.last_match.captures
      row = table.row(label)
      row ? "bc2cpp_declared_param_violation_at(M, #{value}, #{row}, #{pos}, #{table.text(declared)})" : Regexp.last_match(0)
    end
    body = body.gsub(GUARD) do
      recv, index, site = Regexp.last_match.captures
      row = table.row(site)
      next Regexp.last_match(0) unless row

      table.guard_used!
      "bc2cpp_guard_violation(M, #{recv}, #{index}, Bc2cppLabel{#{row}}, "
    end
    head + emit(table) + body
  end

  def c_string(str)
    "\"#{str.gsub(/[^ -~]|["\\]/) { |c| c.bytes.map { |b| format('\\%03o', b) }.join }}\""
  end

  # LABEL_ROWS_NARROW: owner and tail index the texts, so a byte holds them while a gem has at most 256 texts: 4 bytes a
  # row, not 6. A larger table keeps 16-bit fields; the static_assert and the braces' narrowing rule fail the compile
  # rather than truncate an index. BC2CPP_LABEL_ROWS_NARROW=0 keeps the 16-bit fields.
  NARROW_TEXTS = 256

  def narrow_rows?(table, env = ENV)
    env['BC2CPP_LABEL_ROWS_NARROW'] != '0' && table.texts.size <= NARROW_TEXTS
  end

  # The table and the helpers; nothing when no site became a row.
  def emit(table)
    return '' if table.rows.empty?

    narrow = narrow_rows?(table)
    rows = table.rows.map { |owner, name, tail| narrow ? "{#{name}, #{owner}, #{tail}}" : "{#{owner}, #{name}, #{tail}}" }.join(', ')
    row_type = narrow ? 'struct Bc2cppLabelRow { uint16_t name; uint8_t owner, tail; };' : 'struct Bc2cppLabelRow { uint16_t owner, name, tail; };'
    bound = narrow ? "\n  static_assert(sizeof bc2cpp_label_texts / sizeof *bc2cpp_label_texts <= #{NARROW_TEXTS}, \"LABEL_ROWS_NARROW: a text index fits a byte\");" : ''
    <<~CPP + (table.guard_used? ? GUARD_HELPER : '')
      // COMPACT_LABELS (label_table.rb): row -> "Owner#name" + tail, built only when a violation fires.
      static_assert(MRB_PRESYM_MAX < #{TEXT_NAME}, "COMPACT_LABELS: a presym id fits a label row's name field");
      struct Bc2cppLabel { uint16_t row; };
      #{row_type}
      static const char* const bc2cpp_label_texts[#{table.texts.size}] = {
      #{table.texts.map { |t| "  #{c_string(t)}," }.join("\n")}
      };
      static const Bc2cppLabelRow bc2cpp_label_rows[#{table.rows.size}] = { #{rows} };
      // The label's text as a new String's bytes: the String stays in the GC arena of the violation's frame.
      [[maybe_unused, gnu::cold, gnu::noinline]] static const char* bc2cpp_label_cstr(mrb_state* M, uint16_t row) {#{bound}
        const Bc2cppLabelRow& r = bc2cpp_label_rows[row];
        mrb_value s = mrb_str_new_cstr(M, bc2cpp_label_texts[r.owner]);
        mrb_str_cat_lit(M, s, "#");
        if (r.name & #{TEXT_NAME}u) {
          mrb_str_cat_cstr(M, s, bc2cpp_label_texts[r.name & #{TEXT_NAME - 1}u]);
        } else {
          mrb_int n;
          const char* p = mrb_sym_name_len(M, (mrb_sym)r.name, &n);
          mrb_str_cat(M, s, p, n);
        }
        mrb_str_cat_cstr(M, s, bc2cpp_label_texts[r.tail]);
        return RSTRING_PTR(s);
      }
      [[maybe_unused, noreturn, gnu::cold, gnu::noinline]] static void bc2cpp_declared_return_violation_at(mrb_state* M, mrb_value value, uint16_t method, uint16_t declared) {
        bc2cpp_declared_return_violation(M, value, bc2cpp_label_cstr(M, method), bc2cpp_label_texts[declared]);
      }
      [[maybe_unused, noreturn, gnu::cold, gnu::noinline]] static void bc2cpp_declared_param_violation_at(mrb_state* M, mrb_value value, uint16_t method, int position, uint16_t declared) {
        bc2cpp_declared_param_violation(M, value, bc2cpp_label_cstr(M, method), position, bc2cpp_label_texts[declared]);
      }
      [[maybe_unused, noreturn, gnu::cold, gnu::noinline]] static void bc2cpp_declared_keyword_violation_at(mrb_state* M, mrb_value value, uint16_t method, uint16_t declared) {
        bc2cpp_declared_keyword_violation(M, value, bc2cpp_label_cstr(M, method), bc2cpp_label_texts[declared]);
      }
      [[maybe_unused, noreturn, gnu::cold, gnu::noinline]] static void bc2cpp_declared_ivar_violation_at(mrb_state* M, mrb_value value, uint16_t ivar, uint16_t declared) {
        bc2cpp_declared_ivar_violation(M, value, bc2cpp_label_cstr(M, ivar), bc2cpp_label_texts[declared]);
      }
      [[maybe_unused, gnu::cold, gnu::noinline]] static void bc2cpp_declared_ivar_nil_violation_at(mrb_state* M, mrb_value value, uint16_t ivar, uint16_t declared) {
        if (mrb_nil_p(value)) return;
        bc2cpp_declared_ivar_violation(M, value, bc2cpp_label_cstr(M, ivar), bc2cpp_label_texts[declared]);
      }
      // TRUST_DECLARED (bc2cpp.rb): the row forms too.
      #ifdef BC2CPP_TRUST_DECLARED
      #define bc2cpp_declared_return_violation_at(...) __builtin_unreachable()
      #define bc2cpp_declared_param_violation_at(...) __builtin_unreachable()
      #define bc2cpp_declared_keyword_violation_at(...) __builtin_unreachable()
      #define bc2cpp_declared_ivar_violation_at(...) __builtin_unreachable()
      #endif
      [[maybe_unused, gnu::cold, gnu::noinline]] static void bc2cpp_declared_ivar_int_violation_at(mrb_state* M, mrb_value value, uint16_t ivar, uint16_t declared) {
        if (mrb_bigint_p(value)) return;
        bc2cpp_declared_ivar_violation(M, value, bc2cpp_label_cstr(M, ivar), bc2cpp_label_texts[declared]);
      }
      [[maybe_unused, gnu::cold, gnu::noinline]] static void bc2cpp_declared_ivar_int_nil_violation_at(mrb_state* M, mrb_value value, uint16_t ivar, uint16_t declared) {
        if (mrb_nil_p(value) || mrb_bigint_p(value)) return;
        bc2cpp_declared_ivar_violation(M, value, bc2cpp_label_cstr(M, ivar), bc2cpp_label_texts[declared]);
      }
      // TRUST_DECLARED: these forms return for nil or a Bignum alone; any other value is a violation too.
      #ifdef BC2CPP_TRUST_DECLARED
      #define bc2cpp_declared_ivar_nil_violation_at(m, v, ...) (mrb_nil_p(v) ? (void)0 : __builtin_unreachable())
      #define bc2cpp_declared_ivar_int_violation_at(m, v, ...) (mrb_bigint_p(v) ? (void)0 : __builtin_unreachable())
      #define bc2cpp_declared_ivar_int_nil_violation_at(m, v, ...) \
        ((mrb_nil_p(v) || mrb_bigint_p(v)) ? (void)0 : __builtin_unreachable())
      #endif
    CPP
  end

  # GUARD_VIOLATION's entry with the site as a row (symbol_cache.rb): the same text reaches bc2cpp_guard_violation_raise.
  GUARD_HELPER = <<~CPP
    BC2CPP_GUARD_VIOLATION_HEAD static mrb_value bc2cpp_guard_violation(mrb_state* M, mrb_value recv, int i, Bc2cppLabel site, mrb_int argc, ...) {
    #ifdef BC2CPP_GUARD_VIOLATION_DISPATCH
      (void)site;
      mrb_value argv[16];
      va_list ap;
      va_start(ap, argc);
      for (mrb_int k = 0; k < argc && k < 16; k++) argv[k] = va_arg(ap, mrb_value);
      va_end(ap);
      return bc2cpp_funcall_argv(M, recv, bc2cpp_sym(M, i), argc, argv);
    #else
      (void)argc;
      bc2cpp_guard_violation_raise(M, recv, bc2cpp_sym(M, i), bc2cpp_label_cstr(M, site.row));
    #endif
    }
  CPP

  def capture_stdout(enabled)
    original = $stdout
    buffer = StringIO.new
    $stdout = buffer
    at_exit do
      $stdout = original
      original.write(rewrite(buffer.string, enabled)) unless $!
    end
  end
end
