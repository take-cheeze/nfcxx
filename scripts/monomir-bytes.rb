# Propagate zero high bytes of bounded unsigned integers through a
# little-endian transmute. Only optimize private, constant-index reads.
module MonomirBytes
  module_function

  def fold(blocks, locals, bounds)
    return if bounds.empty?
    edges = MonomirScalarize.successors_for(blocks)
    return if edges.empty?
    live = MonomirScalarize.reachable(edges, "0") | ["0"]
    types = locals.to_h
    bounds.each do |id, (array, width, upper)|
      next unless live.include?(id) && types[array] == "[u8; #{width}]"
      first = (int_bit_length(upper) + 7) / 8
      next if first >= width
      read = /^\t\tASSIGN (var\d+) = =#{array}\[(\d+)\];$/
      users = live.select { |n| blocks[n].match?(/\b#{array}\b/) }
      next unless blocks[id].scan(/\b#{array}\b/).size == 1
      users.delete(id)
      next if users.include?("0")
      next unless users.all? do |n|
        blocks[n].lines.grep(/\b#{array}\b/).all? { |line| line.match?(read) }
      end
      # Removing the defining block must make every read unreachable.
      next if id != "0" && !(MonomirScalarize.reachable(edges.merge(id => []), "0") & users).empty?
      users.each do |n|
        blocks[n] = blocks[n].gsub(read) do |line|
          $2.to_i.between?(first, width - 1) ? "\t\tASSIGN #{$1} = 0 u8;" : line
        end
      end
      combine(blocks, users, live, types)
    end
  end

  # Reassociate a run of wrapping products after the byte operand
  # becomes zero. XOR, addition and subtraction all preserve x at zero.
  STEP = /
    \A\t\tASSIGN\ (?<byte>var\d+)\ =\ (?<value>0\ u8|=var\d+\[\d+\]);\n
    \t\tASSIGN\ (?<old>var\d+)\ =\ =(?<dst>\(\*var\d+\)\.\d+|var\d+);\n
    \t\tASSIGN\ (?<wide>var\d+)\ =\ CAST\ \k<byte>\ as\ (?<type>u32|u64);\n
    \t\tASSIGN\ (?<mix>var\d+)\ =\ BINOP\ \k<old>\ [\^+\-]\ \k<wide>;\n
    \t\tCALL\ \k<dst>\ =\ "wrapping_mul"<\k<type>,>\(\k<mix>,\ (?<factor>\d+)\ \k<type>,\ \)\ goto\ (?<next>\d+)\ else\ (?<panic>\d+)\z
  /x

  def combine(blocks, users, live, types)
    steps = users.to_h { |n| [n, STEP.match(blocks[n])] }
    return if steps.empty? || steps.any? { |_, v| v.nil? }
    sample = steps.values.first
    temps = %i[byte old wide mix].map { |key| sample[key] }
    return unless temps.uniq == temps && types[temps.first] == "u8"
    return if temps.include?(sample[:dst])
    return unless temps.drop(1).all? { |v| types[v] == sample[:type] }
    same = %i[byte old dst wide type mix panic]
    return unless steps.values.all? { |m| same.all? { |k| m[k] == sample[k] } }
    return unless blocks[sample[:panic]] == "\t\tDIVERGE"
    # No intermediate value may be read outside the repeated steps.
    return if (live - users).any? { |n| !(blocks[n].scan(/\bvar\d+\b/) & temps).empty? }
    mask = MonomirScalarize::UNSIGNED_MAX.fetch(sample[:type])
    steps.each do |id, m|
      product, target = m[:factor].to_i, m[:next]
      seen = [id]
      while (other = steps[target]) && other[:value] == "0 u8" && !seen.include?(target)
        seen << target
        product = (product * other[:factor].to_i) & mask
        target = other[:next]
      end
      next if seen.size == 1 || seen.include?(target)
      blocks[id] = blocks[id][0...m.begin(:factor)] +
                   "#{product} #{m[:type]}, ) goto #{target} else #{m[:panic]}"
    end
  end
end
