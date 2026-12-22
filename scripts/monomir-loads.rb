# Reuse an integer field read through a shared record argument. The
# original read must dominate every use. Never speculate a new load.
module MonomirLoads
  module_function

  LOAD = /^\t\tASSIGN (var\d+) = =\(\*(arg(\d+))\)\.(\d+);$/
  INT = /\A[ui](?:8|16|32|64|size)\z/

  def reuse(blocks, locals, params, types)
    entry = blocks["0"]
    # Extending live ranges across large functions increases spills.
    return unless entry && blocks.size <= 16 && entry.include?("=(*arg")
    entry.scan(LOAD).each do |src, arg, index, field|
      ty = params[index.to_i]&.match(/\A&(\w+)\z/)
      next unless ty
      info = types[ty[1]]
      next unless info && !info[:tag] && !info[:drop]
      fields = info[:fields]
      # No UnsafeCell, union overlays or references in the record.
      next unless fields && fields.all? { |f| f[:type].match?(INT) }
      next unless fields.map { |f| f[:off] }.uniq.size == fields.size
      int = fields.dig(field.to_i, :type)
      next unless int && locals.find { |k, _| k == src }&.last == int
      place = "(*#{arg}).#{field}"
      lines = blocks.values.flat_map(&:lines)
      init = "\t\tASSIGN #{src} = =#{place};"
      next unless lines.count(init + "\n") == 1
      next unless lines.count { |l| l.include?(place) } > 1
      # The local must be private, singly assigned and used only by value.
      next unless lines.grep(/\b#{src}\b/).all? do |l|
        l.chomp == init || l.match?(/^\t\tASSIGN (?!#{src} )var\d+ = BINOP (?:var\d+|arg\d+) [^ ]+ (?:var\d+|arg\d+);$/)
      end
      # Limit the other uses to direct reads. Reject address escapes,
      # parameter reassignment, volatile operations and arbitrary calls.
      arithmetic = /^\t\tCALL (?:var\d+|RETURN|\(\*var\d+\)) = "wrapping_(?:add|sub|mul)"<#{int},>\(/
      next if lines.any? { |l| l.include?('"') && !arithmetic.match?(l) }
      next if lines.any? { |l| l.start_with?("\t\tCALL ") && !arithmetic.match?(l) }
      next unless lines.grep(/\b#{arg}\b/).all? do |l|
        l.match?(/^\t\tASSIGN var\d+ = =\(\*#{arg}\)\.\d+;$/) ||
          (arithmetic.match?(l) && !l.gsub(place, "").match?(/\b#{arg}\b/))
      end
      blocks.each do |id, text|
        next unless text.include?(place)
        prefix, marker, tail = id == "0" ? text.partition(init) : ["", "", text]
        blocks[id] = prefix + marker + tail.gsub(/#{Regexp.escape(place)}(?=[,;])/, src)
      end
    end
  end
end
