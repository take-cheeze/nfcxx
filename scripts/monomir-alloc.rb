# A container can have an element destructor even when its elements
# are scalars. Keep the field drops (including deallocation) intact.
module MonomirAlloc
  module_function

  def prune(plans, functions)
    return if plans.empty?
    called = plans.values.flat_map { |v| v }.map(&:first).to_h { |name| [name, true] }
    functions.each do |fn|
      body = fn[:body]
      next unless body
      name = fn[:header][/\A([\w$]+)\(&mut \w+\): \(\)\z/, 1]
      next unless name && called[name] && trivial?(body)
      plans[name] = []
    end
  end

  # Follow only straight-line, side-effect-free pointer preparation.
  # Reject loops, indirect writes, opaque calls and real cleanup.
  def trivial?(body)
    return false unless body.bytesize <= 4096
    blocks = body.scan(/^\t(\d+): \{\n(.*?)\n\t\}/m).to_h
    id = "0"
    seen = {}
    loop do
      return false unless blocks[id] && !seen[id]
      seen[id] = true
      lines = blocks[id].split("\n")
      term = lines.pop
      lines.each do |line|
        case line
        when /\A\t\tASSIGN var\d+ = =\(\*arg0\)\.\d+(?: \.\d+)*;\z/,
             /\A\t\tASSIGN var\d+ = CAST var\d+ as \*(?:const|mut) \w+;\z/,
             /\A\t\tASSIGN var\d+ = \{ var\d+, \}: \w+;\z/,
             /\A\t\tASSIGN var\d+ = MAKEDST var\d+, var\d+;\z/,
             "\t\tASSIGN RETURN = ( );", "\t\tDROP arg0;"
          next
        else
          return false
        end
      end
      case term
      when "\t\tRETURN"
        return true
      when /\A\t\tCALL var\d+ = "transmute"<\w+,\*mut \w+,>\(var\d+(?:\.\d+)?, \) goto (\d+) else (\d+)\z/,
           /\A\t\tCALL RETURN = "drop_in_place"<\[(?:[ui](?:8|16|32|64|128|size)|bool|char|f32|f64)\],>\(var\d+, \) goto (\d+) else (\d+)\z/
        return false unless blocks[$2] == "\t\tDIVERGE"
        id = $1
      else
        return false
      end
    end
  end
end
