# frozen_string_literal: true

require 'stringio'

# KEEP_FUSE: an element read that ELEMENT_READ_ROOTS roots right after it (`rN = F(M, ...);` then
# `bc2cpp_keep(M, rN);`) calls F's `_kept` form instead, which roots the result before it returns: one call per site
# in a size build, the same code otherwise (BC2CPP_KEPT_FN). Sound because the root still precedes everything after
# the read: only immediate loads into other registers may sit between, and they run no code and touch no arena.
# A guarded Array read whose other arm is nil (`mrb_array_p(r) ? bc2cpp_ary_entry(M, r, K) : (K == 0 ? r : nil)`,
# K != 0) fuses its Array arm: nil needs no root. BC2CPP_KEEP_FUSE=0 leaves the text.
module KeepFuse
  # Each read with its `_kept` form; a form fuses only where the unit defines it (see wrapper).
  KEPT = { 'bc2cpp_getidx' => 'bc2cpp_getidx_kept', 'bc2cpp_getidx0' => 'bc2cpp_getidx0_kept',
           'bc2cpp_ary_entry' => 'bc2cpp_ary_entry_kept', 'bc2cpp_tuple_entry' => 'bc2cpp_tuple_entry_kept',
           'mrb_hash_get' => 'bc2cpp_hash_get_kept' }.freeze
  READ = /\A([ \t]*r(\d+) = )(\w+)\(M, (.*)\);((?: \/\* [A-Z_]+ \*\/)?\n)\z/
  GUARDED = /\A([ \t]*r(\d+) = mrb_array_p\((r\d+)\) \? )bc2cpp_ary_entry(\(M, \3, (-?\d+)\) : \((-?\d+) == 0 \? \3 : mrb_nil_value\(\)\);\n)\z/
  KEEP = /\A[ \t]*bc2cpp_keep\(M, r(\d+)\);\n\z/
  IMMEDIATE = /\A[ \t]*r(\d+) = mrb_(?:fixnum_value\((?:-?\d+|[A-Za-z_]\w*)\)|nil_value\(\)|true_value\(\)|false_value\(\));\n\z/

  module_function

  def enabled?
    ENV['BC2CPP_KEEP_FUSE'] != '0' && ENV['BC2CPP_GC_KEEP_OVERWRITTEN'] != '0'
  end

  # The `_kept` form of +name+, with its C parameters and the arguments that pass them on.
  def wrapper(name, params, args)
    return '' unless enabled?

    <<~CPP
      BC2CPP_KEPT_FN static inline mrb_value #{KEPT.fetch(name)}(mrb_state* M, #{params}) {
        mrb_value v = #{name}(M, #{args});
        bc2cpp_keep(M, v);
        return v;
      }

    CPP
  end

  # Registered just before KeepSummary, so it runs right after it (at_exit is last-in first-out): every root left
  # is a plain `bc2cpp_keep(M, rN);` line by then.
  def capture_stdout
    original = $stdout
    buffer = StringIO.new
    $stdout = buffer
    at_exit do
      $stdout = original
      original.write(apply(buffer.string)) unless $!
    end
  end

  def apply(text)
    return text unless enabled? && text.include?('bc2cpp_keep(M, r')

    defined = KEPT.select { |_, kept| text.include?(" #{kept}(mrb_state* M,") }
    return text if defined.empty?

    lines = text.lines
    out = []
    i = 0
    while i < lines.size
      fused = fuse_at(lines, i, defined)
      if fused
        out.concat(fused[0])
        i = fused[1]
      else
        out << lines[i]
        i += 1
      end
    end
    out.join
  end

  # [the replacement lines, the index after the keep] when lines[i] is a read whose root follows; nil otherwise.
  def fuse_at(lines, i, defined)
    line = lines[i]
    if (m = READ.match(line)) && defined.key?(m[3]) && balanced?(m[4])
      reg = m[2]
      head = "#{m[1]}#{defined[m[3]]}(M, #{m[4]});#{m[5]}"
    elsif (m = GUARDED.match(line)) && m[5] == m[6] && m[5].to_i != 0 && defined.key?('bc2cpp_ary_entry')
      reg = m[2]
      head = "#{m[1]}#{defined['bc2cpp_ary_entry']}#{m[4]}"
    else
      return nil
    end
    j = i + 1
    j += 1 while j < lines.size && (imm = IMMEDIATE.match(lines[j])) && imm[1] != reg
    k = KEEP.match(lines[j].to_s)
    return nil unless k && k[1] == reg

    [[head, *lines[(i + 1)...j]], j + 1]
  end

  # The argument text closes no parenthesis it did not open, so the line's last `)` is F's own. A literal is refused
  # rather than read.
  def balanced?(args)
    return false if args.match?(/["']/)

    depth = 0
    args.each_char do |c|
      depth += 1 if c == '('
      depth -= 1 if c == ')'
      return false if depth.negative?
    end
    depth.zero?
  end
end
