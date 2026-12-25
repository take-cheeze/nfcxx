# Inline assembly of the monomir dump (Rust's asm!) as Path B's (asm-block ...) statement (docs/notes/inline-asm.md):
#
#   ASM2 ("add {0}, {1:e}""ret", reg(inout reg) var1 => var2, reg(in "rcx") 5 u64 => _, const 3 usize, sym NAME, options(att_syntax,));
#
# parse gives the statement's parts; template gives the text in the form that the block takes: GNU's (%0, %w1), with Rust's
# default syntax, Intel's, between the directives that switch the assembler to it and back. What this does not know gives
# nil, and the caller says that the statement is not translated.
module MonomirAsm
  module_function

  # Each register name of x86-64 as the 64-bit register that holds it.
  REGS = begin
    regs = {}
    %w[a b c d].each { |x| ["r#{x}x", "e#{x}x", "#{x}x", "#{x}l"].each { |n| regs[n] = "r#{x}x" } }
    %w[si di].each { |x| ["r#{x}", "e#{x}", x, "#{x}l"].each { |n| regs[n] = "r#{x}" } }
    (8..15).each { |i| ["r#{i}", "r#{i}d", "r#{i}w", "r#{i}b"].each { |n| regs[n] = "r#{i}" } }
    regs
  end.freeze

  # The operand classes: the block's code, and the modifier of an operand that is written without one.
  CLASSES = { "reg" => ["r", "q"], "reg_abcd" => ["Q", "q"], "reg_byte" => ["r", "b"], "xmm_reg" => ["x", "x"],
              "ymm_reg" => ["x", "t"] }.freeze
  # Rust's modifiers of a general register as GNU's.
  MODIFIERS = { "r" => "q", "e" => "k", "x" => "w", "l" => "b", "h" => "h" }.freeze
  # And of a vector register: its xmm or its ymm name.
  VECTOR_MODIFIERS = { "x" => "x", "y" => "t" }.freeze

  def vector?(code) = code == "x" || code.start_with?("xmm", "ymm")

  # {lines:, params:, options:}, a parameter being {kind: "const" or "sym", value:} or
  # {kind: "reg", dir:, code:, default:, input:, output:} (input and output are nil for `_`), or nil.
  def parse(line)
    text = line[/\AASM2 \((.*)\);?\z/m, 1]
    return nil unless text

    lines = []
    while (m = text.match(/\A"((?:\\.|[^"\\])*)"/m))
      lines << m[1]
      text = m.post_match
    end
    params = []
    options = nil
    until text.empty?
      m = text.match(/\A, (.*?)(?=, (?:reg\((?:in|out|lateout|inout|inlateout) |const |sym |options\([a-z_,]*\)\z)|\z)/m)
      return nil unless m

      text = m.post_match
      item = m[1]
      if item.start_with?("options(")
        options = item[8...-1].split(",")
      elsif item.start_with?("const ")
        value = item[/\Aconst ([+-]?\d+) [iu](?:\d+|size)\z/, 1]
        return nil unless value

        params << { kind: "const", value: value.to_i }
      elsif item.start_with?("sym ")
        params << { kind: "sym", value: item[4..] }
      else
        param = register(item)
        return nil unless param

        params << param
      end
    end
    options ? { lines: lines, params: params, options: options } : nil
  end

  def register(item)
    m = item.match(/\Areg\((\w+) (?:"(\w+)"|(\w+))\) (.+) => (.+)\z/m)
    return nil unless m

    code, default = CLASSES[m[3]] if m[3]
    if m[2]
      code = REGS[m[2]] || m[2][/\A[xy]mm(?:\d|1[0-5])\z/]
      default = !code || !vector?(code) ? "q" : code.start_with?("x") ? "x" : "t"
    end
    # (a register that the call of the block clobbers in any case, and that no operand can take)
    clobber = m[2] && m[4] == "_" && m[5] == "_"
    return nil unless code || (clobber && m[2].match?(/\A(?:r11[dwb]?|[xyz]mm\d+|k[1-7]|mm[0-7]|st\([0-7]\)|cc)\z/))

    { kind: "reg", dir: m[1], code: code, default: default, input: m[4] == "_" ? nil : m[4], output: m[5] == "_" ? nil : m[5],
      clobber: clobber }
  end

  # The template, whose parameter i is operand numbers[i] of the block (nil: a parameter that is no operand of it).
  def template(asm, numbers)
    att = asm[:options].include?("att_syntax")
    ok = true
    body = asm[:lines].map do |line|
      line.gsub(/\\x(\h\h)|\\(.)|\{\{|\{(\d+)(?::(\w))?\}|%/m) do
        hex = $1
        escaped = $2
        index = $3
        letter = $4
        next hex.to_i(16).chr if hex
        next escaped if escaped
        next "{" if $& == "{{"
        next "%%" if $& == "%"

        param = asm[:params][index.to_i]
        number = numbers[index.to_i]
        unless param && number
          ok = false
          next ""
        end
        case param[:kind]
        when "const", "sym" then "%c#{number}"   # (bare in either syntax: AT&T's `$` is the text's own)
        else
          gnu = letter ? (vector?(param[:code]) ? VECTOR_MODIFIERS : MODIFIERS)[letter] : param[:default]
          ok = false unless gnu
          "%#{gnu}#{number}"
        end
      end
    end
    return nil unless ok

    text = body.join("\n")
    att ? text : ".intel_syntax noprefix\n#{text}\n.att_syntax prefix"
  end
end
