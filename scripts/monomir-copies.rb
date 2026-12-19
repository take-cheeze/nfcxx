# Construct large aggregate results directly in the caller's result
# buffer. Smaller returns use registers, where QBE prefers a local slot.
module MonomirCopies
  module_function

  def forward(stmts, body, size, ret, locals, params)
    return unless size > 16 && body.include?("ASSIGN RETURN = ENUM ")
    # Only the final constructor can touch the return place. Restrict
    # payloads to plain scalar locals and arguments so no projection or
    # pointer load can observe a partially written result.
    scalar = /\A(?:bool|char|[ui](?:8|16|32|64|size))\z/
    return unless params.all? { |ty| scalar.match?(ty) }
    types = locals.to_h
    params.each_with_index { |ty, i| types["arg#{i}"] = ty }
    lines = body.lines
    returns = 0
    lines.each_with_index do |line, i|
      next unless line.match?(/\bRETURN\b/)
      if line == "\t\tRETURN\n"
        return unless i > 0 && lines[i - 1].start_with?("\t\tASSIGN RETURN = ENUM ")
        returns += 1
        next
      end
      match = line.match(/^\t\tASSIGN RETURN = ENUM #{Regexp.escape(ret)} \d+ \{ ((?:(?:var|arg)\d+, )*)\};$/)
      return unless match && lines[i + 1] == "\t\tRETURN\n"
      return unless match[1].split(", ").all? { |v| scalar.match?(types[v]) }
    end

    copy = "(copy #{size} %0 $\"retval\")"
    return unless returns > 0 && stmts.count(copy) == returns
    return unless stmts.each_with_index.all? do |st, i|
      st == copy ? stmts[i + 1] == "(return)" : !st.match?(/%0\b/)
    end
    stmts.delete(copy)
    stmts.map! { |st| st.gsub('$"retval"', "%0") }
  end
end
