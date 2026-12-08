# frozen_string_literal: true

# SHARED_ENTRY: under IMPLICIT_STATE, the registered wrapper of a compiled method that only reads its `o` arguments,
# calls `X_impl` and returns through bc2cpp_cfunc_result becomes a tail call of one shared entry per argument count,
# which does those steps with `X_impl` passed by address: `return bc2cpp_shared_entry_oN(M, self, &X_impl);`.
#
# Taken only where `X_impl` is converted (implicit_state.rb), so its address is the state-free function and every
# direct caller keeps the converted call, and where something besides the wrapper calls it, so it stays out of line
# anyway (a sole caller would have it inlined). The shared entry makes the same calls in the same order: the same
# mrb_get_args format, the arena index read before the body runs, the same exit. BC2CPP_SHARED_ENTRY=0 keeps every
# wrapper as it is.
module SharedEntry
  MAX = 6
  ENV_KEY = 'BC2CPP_SHARED_ENTRY'

  module_function

  def on?(env = ENV)
    env[ENV_KEY] != '0'
  end

  # The shared entries, printed with the runtime: for an IMPLICIT_STATE build only, whose `X_impl` takes no state.
  def runtime
    defs = (0..MAX).map do |n|
      args = (0...n).map { |i| "a#{i}" }
      fn_type = "mrb_value (*fn)(#{(['mrb_value'] * (n + 1)).join(', ')})"
      get = n.zero? ? '' : "  mrb_value #{args.join(', ')};\n  mrb_get_args(M, \"#{'o' * n}\", #{args.map { |a| "&#{a}" }.join(', ')});\n"
      "[[gnu::noinline, maybe_unused]] inline mrb_value bc2cpp_shared_entry_o#{n}(mrb_state* M, mrb_value self, #{fn_type}) {\n" \
        "#{get}  return bc2cpp_cfunc_result({M, M->gc.arena_idx, fn(#{(['self'] + args).join(', ')})});\n}\n"
    end
    "// SHARED_ENTRY (shared_entry.rb): one registered wrapper body per argument count.\n" \
      "#if defined(BC2CPP_IMPLICIT_STATE) && BC2CPP_IMPLICIT_STATE\n#{defs.join}#endif\n"
  end

  IDENT = '[A-Za-z_$][\w$]*'
  # A wrapper as printed (and as ARGS_O prints it), with IMPLICIT_STATE's check after its brace.
  WRAPPER = /
    ^(?<head>(?:static[ ])?mrb_value[ ](?<entry>#{IDENT})\(mrb_state\*[ ]M,[ ]mrb_value[ ]self\)[ ]\{(?:[ ]BC2CPP_STATE_CHECK\(M\);)?\n)
    (?:
      (?<decls>(?:[ ][ ]mrb_value[ ]#{IDENT};\n)+)[ ][ ]mrb_get_args\(M,[ ]"(?<fmt>o+)"(?<ptrs>(?:,[ ]&#{IDENT})+)\);\n
    |
      [ ][ ]const[ ]mrb_value\*[ ]bc2cpp_argv[ ]=[ ]bc2cpp_args_o\(M,[ ](?<argc>\d+)\);\n
      (?<reads>(?:[ ][ ]mrb_value[ ]#{IDENT}[ ]=[ ]bc2cpp_argv\[\d+\];\n)+)
    )?
    [ ][ ]return[ ]bc2cpp_cfunc_result\(\{M,[ ]M->gc\.arena_idx,[ ](?<impl>#{IDENT})\(M,[ ]self(?<args>(?:,[ ]#{IDENT})*)\)\}\);\n
    \}\n
  /x

  # The names the wrapper reads, in order, or nil when it does not read them exactly as `X_impl` is called.
  def read_names(m)
    names = if m[:fmt]
              decls = m[:decls].scan(/mrb_value (#{IDENT});/o).flatten
              ptrs = m[:ptrs].scan(/&(#{IDENT})/o).flatten
              return nil unless decls == ptrs && ptrs.size == m[:fmt].size

              ptrs
            elsif m[:argc]
              reads = m[:reads].scan(/mrb_value (#{IDENT}) = bc2cpp_argv\[(\d+)\];/o)
              return nil unless reads.size == m[:argc].to_i && reads.each_with_index.all? { |(_, k), i| k.to_i == i }

              reads.map(&:first)
            else
              []
            end
    names == m[:args].scan(/(#{IDENT})/o).flatten && names.size <= MAX ? names : nil
  end

  # +texts+ as ImplicitState.apply printed them; +before+ the same texts as it read them, +heads+ the converted
  # functions' heads by name.
  def rewrite(texts, before, names, heads)
    return texts unless on?

    calls = Hash.new(0)
    before.each { |t| t.scan(/(?<![\w$])(#{IDENT})\s*\(/o) { calls[Regexp.last_match(1)] += 1 if names.include?(Regexp.last_match(1)) } }
    texts.map do |text|
      text.gsub(WRAPPER) do
        m = Regexp.last_match
        args = read_names(m)
        impl = m[:impl]
        list = heads[impl]
        # Every head of `X_impl` is its own declaration or definition; any other occurrence is a call. Two calls at
        # least: the wrapper's and another.
        if args && names.include?(impl) && list && calls[impl] - list.size >= 2 &&
           list.all? { |h| state_free_values?(h[:params], args.size + 1) }
          "#{m[:head]}  return bc2cpp_shared_entry_o#{args.size}(M, self, &#{impl});\n}\n"
        else
          m[0]
        end
      end
    end
  end

  def state_free_values?(params, count)
    list = ImplicitState.top_level_args(params)
    list.size == count && list.all? { |a| a.match?(/\Amrb_value(?:\s+#{IDENT})?\z/o) }
  end
end
