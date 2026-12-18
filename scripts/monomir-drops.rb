# Flatten small, unconditional destructor sequences. Respect the order
# in the dump and stop at the first nontrivial glue body.
module MonomirDrops
  module_function

  def plans(functions, types)
    bodies = {}
    methods = {}
    functions.each do |fn|
      name, ty = fn[:header].scan(/\A([\w$]+)\(&move (\w+)\): \(\)\z/).first
      bodies[ty] = fn[:body] if ty && types.dig(ty, :drop) == name
      name, ty = fn[:header].scan(/\A([\w$]+)\(&mut (\w+)\): \(\)\z/).first
      methods[name] = ty if name
    end
    plans = {}
    bodies.each do |ty, body|
      next unless body && !types[ty][:tag]
      actions = []
      # A wrapper may call Drop::drop before dropping its fields.
      if body.start_with?("\tlet ")
        m = body.match(/\A\tlet (var\d+): &mut #{ty};\n\t0: \{\n\t\tASSIGN RETURN = \( \);\n\t\tASSIGN \1 = &mut \(\*arg0\);\n\t\tCALL RETURN = ([\w$]+)\(\1, \) goto 2 else 1\n\t\}\n\t1: \{\n\t\tDIVERGE\n\t\}\n\t2: \{\n/)
        next unless m && methods[m[2]] == ty
        actions << [m[2], 0]
        body = body.delete_prefix(m[0])
      else
        prefix = "\t0: {\n\t\tASSIGN RETURN = ( );\n"
        next unless body.start_with?(prefix)
        body = body.delete_prefix(prefix)
      end
      next unless body.match?(/\A(?:\t\tDROP \(\*arg0\)\.\d+;\n)*\t\tRETURN\n\t\}\z/)
      fields = body.scan(/DROP \(\*arg0\)\.(\d+);/).flatten
      next if fields.size > 3
      expected = actions.size + fields.size
      fields.each do |index|
        field = types[ty][:fields][index.to_i]
        glue = field && types.dig(field[:type], :drop)
        break unless glue
        actions << [glue, field[:off]]
      end
      next unless actions.size == expected
      plans[types[ty][:drop]] = actions unless actions.empty?
    end
    plans
  end

  def expand(plans, glue, offset = 0, depth = 0)
    return [[glue, offset]] if depth >= 3 || !plans[glue]
    plans[glue].flat_map { |target, off| expand(plans, target, offset + off, depth + 1) }
  end
end
