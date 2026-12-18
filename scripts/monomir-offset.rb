# Move a single-use isize negation into the scale of a pointer offset.
# Only unchecked_sub is eligible: MIN is excluded by the intrinsic's
# precondition, and offset already requires the byte displacement to fit.
module MonomirOffset
  module_function

  def fold(blocks)
    negative = {}
    blocks.each do |id, text|
      next unless text.include?('"unchecked_sub"<isize,>')
      sub = text.match(/^\t\tCALL (var\d+) = "unchecked_sub"<isize,>\(\+0 isize, ((?:arg|var)\d+), \) goto (\d+) else (\d+)\z/)
      next unless sub
      dst, src, target, panic = sub.captures
      next if target == "0" || blocks[panic] != "\t\tDIVERGE"
      next unless blocks[target]&.match?(/\A\t\tCALL var\d+ = "offset"<\*(?:mut|const) [\w$]+,isize,>\((?:arg|var)\d+, #{dst}, \) goto \d+ else \d+\z/)
      # No address escape, additional uses or alternate incoming edges.
      uses ||= blocks.values.join("\n").scan(/\bvar\d+\b/).tally
      next unless uses[dst] == 2
      edges ||= MonomirScalarize.successors_for(blocks)
      next unless edges.select { |_, targets| targets.include?(target) }.keys == [id]
      blocks[id] = text.sub(sub[0], "\t\tASSIGN #{dst} = =#{src};\n\t\tGOTO #{target}")
      negative[target] = true
    end
    negative
  end
end
