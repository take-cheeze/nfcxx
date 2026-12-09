# frozen_string_literal: true

require_relative 'entry_glue'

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

  # The shared entry for +n+ `o` arguments, a block when +blk+, and an `X_impl` that takes the state when +state+.
  def entry_name(n, blk, state)
    "bc2cpp_shared_entry_#{state ? 'm' : 'o'}#{n}#{blk ? 'b' : ''}"
  end

  # The shared entries, printed with the runtime: for an IMPLICIT_STATE build only. One the generated code never
  # names is never emitted (inline).
  def runtime
    defs = [false, true].flat_map do |state|
      [false, true].flat_map do |blk|
        (0..MAX).map do |n|
          args = (0...n).map { |i| "a#{i}" }
          args << 'b' if blk
          params = [*(['mrb_state*'] if state), *(['mrb_value'] * (args.size + 1))]
          fmt = "#{'o' * n}#{blk ? '&' : ''}"
          init = blk ? ' = mrb_nil_value()' : ''
          get = if args.empty?
                  ''
                elsif !blk && EntryGlue.on? && n <= EntryGlue::ARGS_O_MAX
                  # ARGS_O (entry_glue.rb): the same mrb_get_args call, as every all-`o` wrapper makes it.
                  "  const mrb_value* bc2cpp_argv = bc2cpp_args_o(M, #{n});\n" +
                    args.each_with_index.map { |a, i| "  mrb_value #{a} = bc2cpp_argv[#{i}];\n" }.join
                else
                  "  mrb_value #{args.map { |a| a == 'b' ? "b#{init}" : a }.join(', ')};\n" \
                    "  mrb_get_args(M, \"#{fmt}\", #{args.map { |a| "&#{a}" }.join(', ')});\n"
                end
          call = [*('M' if state), 'self', *args].join(', ')
          "[[gnu::noinline, maybe_unused]] inline mrb_value #{entry_name(n, blk, state)}(mrb_state* M, mrb_value self, " \
            "mrb_value (*fn)(#{params.join(', ')})) {\n#{get}  return bc2cpp_cfunc_result({M, M->gc.arena_idx, fn(#{call})});\n}\n"
        end
      end
    end
    "// SHARED_ENTRY (shared_entry.rb): one registered wrapper body per shape.\n" \
      "#if defined(BC2CPP_IMPLICIT_STATE) && BC2CPP_IMPLICIT_STATE\n#{defs.join}#endif\n"
  end

  IDENT = '[A-Za-z_$][\w$]*'
  # A wrapper as printed (and as ARGS_O prints it), with IMPLICIT_STATE's check after its brace.
  WRAPPER = /
    ^(?<head>(?:static[ ])?mrb_value[ ](?<entry>#{IDENT})\(mrb_state\*[ ]M,[ ]mrb_value[ ]self\)[ ]\{(?:[ ]BC2CPP_STATE_CHECK\(M\);)?\n)
    (?:
      (?<decls>(?:[ ][ ]mrb_value[ ]#{IDENT};\n)*)(?<blk>[ ][ ]mrb_value[ ]bc2cpp_blk[ ]=[ ]mrb_nil_value\(\);\n)?
      [ ][ ]mrb_get_args\(M,[ ]"(?<fmt>o*&?)"(?<ptrs>(?:,[ ]&#{IDENT})+)\);\n
    |
      [ ][ ]const[ ]mrb_value\*[ ]bc2cpp_argv[ ]=[ ]bc2cpp_args_o\(M,[ ](?<argc>\d+)\);\n
      (?<reads>(?:[ ][ ]mrb_value[ ]#{IDENT}[ ]=[ ]bc2cpp_argv\[\d+\];\n)+)
    )?
    [ ][ ]return[ ]bc2cpp_cfunc_result\(\{M,[ ]M->gc\.arena_idx,[ ](?<impl>#{IDENT})\(M,[ ]self(?<args>(?:,[ ]#{IDENT})*)\)\}\);\n
    \}\n
  /x

  # [the `o` names the wrapper reads in order, whether it reads the block], or nil when it does not hand them to
  # `X_impl` exactly as read.
  def read_names(m)
    blk = false
    names = if m[:fmt]
              decls = m[:decls].scan(/mrb_value (#{IDENT});/o).flatten
              ptrs = m[:ptrs].scan(/&(#{IDENT})/o).flatten
              blk = m[:fmt].end_with?('&')
              return nil unless blk == !m[:blk].nil? && (!blk || ptrs.pop == 'bc2cpp_blk')
              return nil unless decls == ptrs && ptrs.size == m[:fmt].count('o')

              ptrs
            elsif m[:argc]
              reads = m[:reads].scan(/mrb_value (#{IDENT}) = bc2cpp_argv\[(\d+)\];/o)
              return nil unless reads.size == m[:argc].to_i && reads.each_with_index.all? { |(_, k), i| k.to_i == i }

              reads.map(&:first)
            else
              []
            end
    return nil unless names.size <= MAX && names + (blk ? ['bc2cpp_blk'] : []) == m[:args].scan(/(#{IDENT})/o).flatten

    [names, blk]
  end

  # +texts+ as ImplicitState.apply printed them; +before+ the same texts as it read them, +heads+ the converted
  # functions' heads by name.
  def rewrite(texts, before, names, heads)
    return texts unless on?

    calls = Hash.new(0)
    before.each { |t| t.scan(/(?<![\w$])(#{IDENT})\s*\(/o) { calls[Regexp.last_match(1)] += 1 if heads.key?(Regexp.last_match(1)) } }
    texts.map do |text|
      text.gsub(WRAPPER) do
        m = Regexp.last_match
        names_blk = read_names(m)
        impl = m[:impl]
        list = heads[impl]
        state = !names.include?(impl)
        # Every head of `X_impl` is its own declaration or definition; any other occurrence is a call. Two calls at
        # least: the wrapper's and another. A converted `X_impl` is taken state-free; one kept (an address taken
        # already, say) with its state, which costs its direct callers nothing more.
        if names_blk && list && calls[impl] - list.size >= 2 &&
           list.all? { |h| state_free_values?(h[:params], names_blk[0].size + 1 + (names_blk[1] ? 1 : 0)) }
          "#{m[:head]}  return #{entry_name(names_blk[0].size, names_blk[1], state)}(M, self, &#{impl});\n}\n"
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
