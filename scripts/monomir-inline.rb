# Fuse an immediate two-arm match with a private closure specialization.
module MonomirInline
  module_function

  def fuse(functions, types)
    private_fns = functions.select { |fn| fn[:specialized] }.to_h { |fn| [fn[:header].partition("(").first, fn] }
    return if private_fns.empty?
    wrappers = {}
    functions.each do |caller|
      body = caller[:body]
      next unless body && !caller[:specialized] && body.include?("SWITCH ")
      entry = body[/^\t0: \{\n(.*?)\n\t\}/m, 1]
      next unless entry
      site = entry.match(/^\t\tCALL (var\d+) = ([\w$]+)\(((?:(?:var|arg)\d+(?:\.\d+)?, )+)\) goto (\d+) else (\d+)\z/)
      next unless site && private_fns[site[2]]
      expanded = inline(body, site, private_fns[site[2]], types)
      next unless expanded
      caller[:body] = expanded
      wrappers[caller[:header].partition("(").first] = caller.dup if caller[:header]
    end
    fuse_outer(functions, wrappers, types)
  end

  # An inlined consumer can itself return an enum through a shared
  # return block. Expose those constructors only in the private copy.
  def direct_returns(fn, types)
    body = fn[:body]
    ret = fn[:header][/\): (\w+)\z/, 1]
    return unless ret && types[ret] && !types[ret][:drop]
    join = body.match(/^\t(\d+): \{\n\t\tASSIGN RETURN = =(var\d+);\n\t\tRETURN\n\t\}$/)
    return unless join && join[1] != "0" && body.include?("\tlet #{join[2]}: #{ret};\n")
    target, result = join.captures
    cfg = body.scan(/^\t(\d+): \{\n(.*?)\n\t\}/m).to_h
    edges = MonomirScalarize.successors_for(cfg)
    return if edges.empty?
    preds = edges.keys.select { |id| edges[id].include?(target) }
    return unless preds.size == 2
    flag = body[/^\tlet (df\d+) = 0;$/, 1]
    return unless flag
    copy = body.sub(join[0]) { "\t#{target}: {\n\t\tDIVERGE\n\t}" }
    preds.each do |id|
      ctor = cfg[id].match(/^\t\tASSIGN #{result} = (ENUM #{ret} [01] \{ [^;\n]*\});\n\t\tSETFLAG (df\d+) = 1;\n\t\tGOTO #{target}\z/)
      return unless ctor && ctor[2] == flag
      rewritten = cfg[id].delete_suffix(ctor[0]) + "\t\tASSIGN RETURN = #{ctor[1]};\n\t\tRETURN"
      copy = copy.sub("\t#{id}: {\n#{cfg[id]}\n\t}") { "\t#{id}: {\n#{rewritten}\n\t}" }
    end
    # Only a dead drop of the result with an initially clear flag
    # may remain. Any other flag use prevents this transformation.
    copy = copy.sub("\tlet #{flag} = 0;\n", "").gsub("\t\tDROP #{result} IF #{flag};\n", "")
    return if copy.match?(/^\t\t.*\b(?:#{result}|#{flag})\b/)
    fn.merge(body: copy)
  end

  def fuse_outer(functions, wrappers, types)
    return if wrappers.empty?
    functions.each do |caller|
      body = caller[:body]
      next unless body && !caller[:specialized] && body.include?("SWITCH ")
      body.scan(/^\t\tCALL (var\d+) = ([\w$]+)\(((?:(?:var|arg)\d+, )+)\) goto (\d+) else (\d+)$/) do
        site = Regexp.last_match
        callee = wrappers[site[2]]
        next unless callee && callee[:header] != caller[:header]
        direct = direct_returns(callee, types)
        next unless direct
        expanded = inline(body, site, direct, types)
        next unless expanded
        caller[:body] = expanded
        break
      end
    end
  end

  def inline(body, site, fn, types)
    dst, _, actuals, resume, unwind = site.captures
    header = fn[:header].match(/\A[\w$]+\((.*)\): (\w+)\z/)
    return unless header
    ret = header[2]
    args = actuals.split(", ")
    params = header[1].split(", ")
    return unless params.size == args.size && params.all? do |t|
      t.match?(/\A(?:&\w+|[ui](?:8|16|32|64|size)|bool)\z/) ||
        (types[t] && !types[t][:drop] && !types[t][:tag] && types[t][:fields]&.size == 1 &&
         types[t][:fields][0][:type].match?(/\A&\w+\z/))
    end
    return unless body.include?("\tlet #{dst}: #{ret};\n") && body.include?("\t#{unwind}: {\n\t\tDIVERGE\n\t}")
    join = body.match(/^\t#{resume}: \{\n((?:\t\tDROP var\d+;\n)*)\t\tSWITCH #{dst} \{ (\d+), (\d+) \}\n\t\}/)
    return unless join && !join[1].include?("DROP #{dst};")
    # A destructor at the join might observe or change the discriminant.
    return unless join[1].scan(/var\d+/).all? do |var|
      ty = body[/^\tlet #{var}: (.+);$/, 1]
      ty && (ty.start_with?("&") || (types[ty] && !types[ty][:drop]))
    end
    code = fn[:body]
    return if code.bytesize > (fn[:specialized] ? 24576 : 32768) || code.match?(/\b(?:df\d+|SETFLAG|SCOPEEND|PANIC|asm)\b/)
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
    code.scan(/^\tlet (var\d+):/).flatten.each do |v|   # (not `|v,|`: mruby's compiler, which mrbbc builds with, reads that as |v|)
      names[v] = "var#{fresh}"
      fresh += 1
    end
    code = code.gsub(/\b(?:var|arg)\d+\b/) { |v| names.fetch(v) { return } }
    start = code.index(/^\t0: \{/)
    return unless start
    decls << code[0...start] << "\tlet var#{fresh}: #{ret};\n"
    cfg = code[start..].scan(/^\t(\d+): \{\n(.*?)\n\t\}/m).to_h
    return if cfg.size > (fn[:specialized] ? 64 : 96) || MonomirScalarize.successors_for(cfg).empty?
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
