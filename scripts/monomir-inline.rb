# Fuse an immediate two-arm match with a private closure specialization.
module MonomirInline
  module_function

  def fuse(functions, types)
    private_fns = functions.select { |fn| fn[:specialized] }.to_h { |fn| [fn[:header].partition("(").first, fn] }
    return if private_fns.empty?
    functions.each do |caller|
      body = caller[:body]
      next unless body && !caller[:specialized] && body.include?("SWITCH ")
      entry = body[/^\t0: \{\n(.*?)\n\t\}/m, 1]
      next unless entry
      site = entry.match(/^\t\tCALL (var\d+) = ([\w$]+)\(((?:(?:var|arg)\d+(?:\.\d+)?, )+)\) goto (\d+) else (\d+)\z/)
      next unless site && private_fns[site[2]]
      caller[:body] = inline(body, site, private_fns[site[2]], types) || body
    end
  end

  def inline(body, site, fn, types)
    dst, _, actuals, resume, unwind = site.captures
    header = fn[:header].match(/\A[\w$]+\((.*)\): (\w+)\z/)
    return unless header
    ret = header[2]
    args = actuals.split(", ")
    params = header[1].split(", ")
    return unless params.size == args.size && params.all? { |t| t.match?(/\A(?:&\w+|[ui](?:8|16|32|64|size)|bool)\z/) }
    return unless body.include?("\tlet #{dst}: #{ret};\n") && body.include?("\t#{unwind}: {\n\t\tDIVERGE\n\t}")
    join = body.match(/^\t#{resume}: \{\n((?:\t\tDROP var\d+;\n)*)\t\tSWITCH #{dst} \{ (\d+), (\d+) \}\n\t\}/)
    return unless join && !join[1].include?("DROP #{dst};")
    # A destructor at the join might observe or change the discriminant.
    return unless join[1].scan(/var\d+/).all? do |var|
      ty = body[/^\tlet #{var}: (.+);$/, 1]
      ty && (ty.start_with?("&") || (types[ty] && !types[ty][:drop]))
    end
    code = fn[:body]
    return if code.bytesize > 24576 || code.match?(/\b(?:df\d+|SETFLAG|SCOPEEND|PANIC|asm)\b/)
    return if code.gsub(/"(?:Rust|C|[\w-]+)"/, "").include?('"')
    return if code.match?(/^\t\tASSIGN .* = "/)
    # Fresh locals preserve argument evaluation order, including projected
    # arguments. Keep the return private until the callee finishes its drops.
    base = body.scan(/^\t(\d+): \{$/).flatten.map(&:to_i).max + 1
    fresh = body.scan(/^\tlet var(\d+):/).flatten.map(&:to_i).max + 1
    names = {}
    decls = +""
    init = +""
    params.each_with_index do |ty, i|
      names["arg#{i}"] = "var#{fresh}"
      decls << "\tlet var#{fresh}: #{ty};\n"
      init << "\t\tASSIGN var#{fresh} = =#{args[i]};\n"
      fresh += 1
    end
    code.scan(/^\tlet (var\d+):/) do |v,|
      names[v] = "var#{fresh}"
      fresh += 1
    end
    code = code.gsub(/\b(?:var|arg)\d+\b/) { |v| names.fetch(v) { return } }
    start = code.index(/^\t0: \{/)
    return unless start
    decls << code[0...start] << "\tlet var#{fresh}: #{ret};\n"
    cfg = code[start..].scan(/^\t(\d+): \{\n(.*?)\n\t\}/m).to_h
    return if cfg.size > 64 || MonomirScalarize.successors_for(cfg).empty?
    return unless code[start..] == cfg.map { |id, text| "\t#{id}: {\n#{text}\n\t}" }.join("\n")
    # Redirect each constructor to its known arm. The original switch
    # remains in place for any other incoming edge.
    blocks = cfg.map do |id, text|
      case text.lines.last
      when /\A\t\tRETURN\z/
        ctor = text.match(/^\t\tASSIGN RETURN = ENUM #{ret} ([01]) \{ [^;\n]*\};\n(?:\t\tDROP var\d+;\n)*\t\tRETURN\z/)
        return unless ctor && text.scan(/\bRETURN\b/).size == 2
        text = text.sub("ASSIGN RETURN =", "ASSIGN var#{fresh} =")
        text = text.sub(/\t\tRETURN\z/) { "\t\tASSIGN #{dst} = =var#{fresh};\n#{join[1]}\t\tGOTO #{join[2 + ctor[1].to_i]}" }
      when /\A\t\t(?:CALL .* goto \d+ else \d+|GOTO \d+|IF var\d+ goto \d+ else \d+|DIVERGE|SWITCH var\d+(?:@\d+ \.\d+)? \{ [\d, ]+ \})\z/
        return if text.match?(/\bRETURN\b/)
        text = text.gsub(/( goto | else |GOTO )(\d+)/) { "#{$1}#{base + $2.to_i}" }
        text = text.sub(/(SWITCH .* \{ )([\d, ]+) \}\z/) { "#{$1}#{$2.gsub(/\d+/) { |n| (base + n.to_i).to_s }} }" }
      else
        return
      end
      "\t#{base + id.to_i}: {\n#{text}\n\t}"
    end
    decls + body.sub(site[0]) { init + "\t\tGOTO #{base}" } + "\n" + blocks.join("\n")
  end
end
