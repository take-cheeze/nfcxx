# Local loop transformations for the code generator. The borrow checker
# and the C backend see the original MIR.
module MonomirLoops
  module_function

  # Resolve the method from the actual vtable relocation, including when
  # the closure's mangled name is hashed. Only handle a single tuple
  # argument and a scalar result.
  def methods_for(statics, types, functions)
    bodies = {}
    functions.each do |fn|
      next unless fn[:body]
      m = fn[:header].match(/\A([\w$]+)\((&mut \w+), (\w+)\): (bool|[ui](?:8|16|32|64|size))\z/)
      bodies[m[1]] = [m[2], m[3], m[4], fn[:body]] if m
    end
    methods = {}
    statics.each do |st|
      next unless st[:type].include?("FnMutvtable")
      relocs = st[:init][/"\{(@[^}]+)\};?\z/, 1]
      fields = types.dig(st[:type], :fields)
      next unless fields && relocs
      fields.each_with_index do |field, index|
        sig = field[:type].match(/\Aextern "rust-call" fn\(&mut \(\), (\w+), \) -> (\w+)\z/)
        next unless sig
        name = relocs[/@#{field[:off]}\+8 = ([\w$]+),/, 1]
        arg = types.dig(sig[1], :fields)
        next unless arg&.size == 1 && arg.first[:type].match?(/\A(?:bool|[ui](?:8|16|32|64|size))\z/)
        entry = bodies[name]
        next unless entry && entry[1, 2] == sig.captures
        methods[[st[:name], index.to_s]] = [st[:type], *entry]
      end
    end
    methods
  end

  # A reborrow, the argument tuple and both halves of the object must be
  # built together. Reject any other use of the dispatch temporaries.
  def dispatch(body, fat, table, self_ty, methods)
    site = body.match(/
      ^\t\tASSIGN\ (var\d+)\ =\ &mut\ \(\*#{fat}\);\n
      (\t\tASSIGN\ (var\d+)\ =\ \(\ var\d+,\ \);\n)
      \t\tASSIGN\ (var\d+)\ =\ DSTPTR\ \1;\n
      \t\tASSIGN\ (var\d+)\ =\ DSTMETA\ \1;\n
      \t\tCALL\ (var\d+)\ =\ \(\(\*\5\)\.(\d+)\)\(\4,\ \3,\ \)\ goto\ (\d+)\ else\ (\d+)$
    /x)
    return unless site
    receiver, _, tuple, data, meta, dest, slot, _, unwind = site.captures
    vt, ptr_ty, args_ty, ret, code = methods[[table, slot]]
    return unless code && self_ty == ptr_ty
    locals = body.scan(/^\tlet (var\d+): (.+);$/).to_h
    return unless locals[tuple] == args_ty && locals[dest] == ret && locals[meta] == "*const #{vt}"
    return unless [receiver, data, meta, tuple].all? do |v|
      body.scan(/\b#{v}\b/).size == site[0].scan(/\b#{v}\b/).size + 1
    end
    return unless body.include?("\t#{unwind}: {\n\t\tDIVERGE\n\t}")
    [site, code]
  end

  # Splice a small closure into one dispatch site. Restrict argument
  # references to dereferencing self and reading the scalar tuple field.
  # Clone only simple branches and calls with diverging unwind edges.
  def inline_closure(body, site, code, thin)
    return if code.bytesize > 8192 || code.match?(/\b(?:df\d+|SWITCH|SETFLAG|SCOPEEND|PANIC|asm)\b/)
    return if code.gsub(/"(?:Rust|C|core-[0-9_]+|[a-z_]+)"/, "").include?('"')
    return if code.match?(/^\t\tASSIGN .* = "/)
    return if code.gsub(/(?:ASSIGN|CALL) RETURN = |^\t\tRETURN$/, "").match?(/\bRETURN\b/)
    return if code.gsub("(*arg0)", "").gsub("DROP arg0;", "").gsub(/\barg1\.0\b/, "").match?(/\barg\d+\b/)
    return if code.match?(/(?:ASSIGN|CALL) arg1|&(?:mut )?arg1/)
    # The closure must have ordinary, locally numbered control flow.
    cfg = code.scan(/^\t(\d+): \{\n(.*?)\n\t\}/m).to_h
    return unless cfg.key?("0")
    return unless cfg.values.all? do |block|
      case block.lines.last
      when /\A\t\tCALL .* goto \d+ else (\d+)\z/ then cfg[$1] == "\t\tDIVERGE"
      when /\A\t\t(?:RETURN|DIVERGE|GOTO \d+|IF var\d+ goto \d+ else \d+)\z/ then true
      else false
      end
    end
    _, pack, tuple, _, _, dest, _, resume, = site.captures
    result_type = body[/^\tlet #{dest}: (.+);$/, 1]
    base = body.scan(/^\t(\d+): \{$/).flatten.map(&:to_i).max + 1
    next_var = body.scan(/^\tlet var(\d+):/).flatten.map(&:to_i).max + 1
    names = {"arg0" => thin, "arg1" => tuple}
    code.scan(/^\tlet (var\d+):/).flatten.each do |v|   # (not `|v,|`: mruby's compiler, which mrbbc builds with, reads that as |v|)
      names[v] = "var#{next_var}"
      next_var += 1
    end
    code = code.gsub(/\b(?:var|arg)\d+\b/) { |v| names.fetch(v) { return } }
    start = code.index(/^\t0: \{/)
    return unless start
    decls = code[0...start]
    # Publish the result only on a normal return, after any cleanup.
    result = "var#{next_var}"
    decls += "\tlet #{result}: #{result_type};\n"
    blocks = code[start..]
    blocks = blocks.gsub(/(^\t| goto | else |GOTO )(\d+)/) { "#{$1}#{base + $2.to_i}" }
    blocks = blocks.gsub(/\b(ASSIGN|CALL) RETURN = /) { "#{$1} #{result} = " }
                   .gsub(/^\t\tRETURN$/, "\t\tASSIGN #{dest} = =#{result};\n\t\tGOTO #{resume}")
    decls + body.sub(site[0]) { pack + "\t\tGOTO #{base}" } + "\n" + blocks
  end

  # Split a pair of captures into two shared-reference arguments when
  # the second is reborrowed from a nested single-field environment.
  # Keep the actual dereferences in the closure, at the original call.
  def split_captures(body, make, ptr, self_ty, code, types, arg)
    outer = self_ty.delete_prefix("&mut ")
    fields = types.dig(outer, :fields)
    return unless fields&.size == 2 && !types[outer][:drop] && !types[outer][:tag]
    first, inner = fields.map { |f| f[:type] }
    return unless first.match?(/\A&\w+\z/) && inner.start_with?("&mut ")
    ty = inner.delete_prefix("&mut ")
    captures = types.dig(ty, :fields)
    return unless captures&.size == 1 && !types[ty][:tag] && !types[ty][:drop]
    second = captures[0][:type]
    return unless second.match?(/\A&\w+\z/) && ![first, second].include?("&str")

    init = body.match(/
      ^\t\tASSIGN\ (var\d+)\ =\ &mut\ (arg\d+);\n
      \t\tASSIGN\ (var\d+)\ =\ \{\ ((?:var|arg)\d+),\ \1,\ \}:\ #{outer};\n
      \t\tASSIGN\ #{ptr}\ =\ &mut\ \3;\n#{Regexp.escape(make)}$
    /x)
    return unless init
    # Do not snapshot through an environment whose address could have
    # escaped to another argument.
    return unless body.scan(/\b#{init[2]}\b/).size == 1
    borrow = code.match(/^\t\tASSIGN (var\d+) = &mut \(\*\(\*#{arg}\)\.1\);\n/)
    return unless borrow
    ref = borrow[1]
    read = code.match(/^\t\tASSIGN (var\d+) = &\(\*\(\*#{ref}\)\.0\);$/)
    return unless read
    added = "arg#{arg.delete_prefix("arg").to_i + 1}"
    rewritten = code.sub(borrow[0], "").sub(read[0], "\t\tASSIGN #{read[1]} = =#{added};")
    rewritten = rewritten.gsub(/^\t\tDROP (?:#{ref}|#{arg});\n/, "")
    return if rewritten.match?(/^\t\t.*\b#{ref}\b/)
    return unless rewritten.lines.grep(/\b#{arg}\b/).all? { |l| l.match?(/^\t\tASSIGN var\d+ = =\(\*#{arg}\)\.0;$/) }
    ["#{first}, #{second}", "#{init[4]}, #{init[2]}.0", rewritten.gsub("=(*#{arg}).0;", "=#{arg};")]
  end

  # Specialize a consumer only at a direct call with a freshly built
  # final trait argument. Other callers keep the unspecialized definition.
  def specialize(functions, statics, types)
    methods = methods_for(statics, types, functions)
    return if methods.empty?
    by_name = functions.to_h { |fn| [fn[:header].partition("(").first, fn] }
    copies = {}
    functions.each do |fn|
      body = fn[:body]
      next unless body && body.include?("MAKEDST ") && body.include?("ADDROF ")
      body.scan(/^\t\tASSIGN (var\d+) = MAKEDST (var\d+), ADDROF ([\w$]+);$/) do |fat, ptr, table|
        dyn = body[/^\tlet #{fat}: (&mut dyn \w+);$/, 1]
        self_ty = body[/^\tlet #{ptr}: (&mut \w+);$/, 1]
        next unless dyn && self_ty
        make = "\t\tASSIGN #{fat} = MAKEDST #{ptr}, ADDROF #{table};"
        uses = body.lines.grep(/\b#{fat}\b/).map(&:chomp)
        uses -= ["\tlet #{fat}: #{dyn};", "\t\tDROP #{fat};"]
        next unless uses.size == 2 && uses.first == make
        call = uses.last.match(/\A\t\tCALL var\d+ = ([\w$]+)\(((?:(?:(?:var|arg)\d+|[+-]?\d+ [ui]\w+), )*)#{fat}, \) goto \d+ else \d+\z/)
        if call && body.include?(make + "\n" + call[0])
          callee = by_name[call[1]]
          next unless callee && callee[:body] && callee[:body].bytesize < 32768
          header = callee[:header]
          # Match simple signatures only. Keep exports and nested function
          # types on the original ABI.
          next unless header.match?(/\A[\w$]+\((?:[&*\w ]+, )+#{dyn}\): \w+\z/)
          next unless header.count(",") == call[2].count(",")
          arg = "arg#{call[2].count(",")}"
          site, code = dispatch(callee[:body], arg, table, self_ty, methods)
          next unless site
          remaining = callee[:body].sub(site[0], "").gsub("DROP #{arg};", "")
          next if remaining.match?(/\b#{arg}\b/)
          specialized = inline_closure(callee[:body], site, code, arg)
          next unless specialized
          name = "ZRclosure_#{MonomirSha256.hexdigest(call[1] + ":" + table)}"
          new_header = header.sub(call[1], name).sub(", #{dyn}): ", ", #{self_ty}): ")
          actual = ptr
          if (split = split_captures(body, make, ptr, self_ty, specialized, types, arg))
            signature, actual, specialized = split
            name += "_refs"
            new_header = header.sub(call[1], name).sub(", #{dyn}): ", ", #{signature}): ")
          end
          copies[name] ||= {specialized: true, header: new_header, body: specialized}
          body = body.sub(make + "\n" + call[0]) do
            call[0].sub(call[1], name).sub("#{fat}, )", "#{actual}, )")
          end
        elsif uses.last.match?(/\A\t\tASSIGN var\d+ = &mut \(\*#{fat}\);\z/)
          site, code = dispatch(body, fat, table, self_ty, methods)
          next unless site && body[/^\t0: \{\n(.*?)^\t\}/m, 1]&.include?(make)
          next unless body.index(make) < site.begin(0)
          thin = "var#{body.scan(/^\tlet var(\d+):/).flatten.map(&:to_i).max + 1}"
          captured = "\tlet #{thin}: #{self_ty};\n" + body.sub(make, "\t\tASSIGN #{thin} = =#{ptr};")
          body = inline_closure(captured, site, code, thin) || body
        end
      end
      fn[:body] = body
    end
    functions.concat(copies.values)
  end

  # Match the inlined slice::Iter<u8> constructor and next() from the
  # pinned library. Lowercase placeholders are distinct MIR locals and
  # uppercase placeholders are block labels. Follow actual successor
  # labels, so numbering and block order do not matter.
  BYTE_ITER = {
    start: <<~MIR,
      ASSIGN $base = &$array;
      ASSIGN $slice = MAKEDST $base, $COUNT usize;
      ASSIGN $wide = CAST $slice as *const [u8];
      ASSIGN $len = DSTMETA $wide;
      ASSIGN $ptr = CAST $slice as *const [u8];
      ASSIGN $wrapped = { $ptr, }: $WIDE;
      CALL $raw = "transmute"<$WIDE,*mut [u8],>($wrapped, ) goto $DATA else $PANIC
    MIR
    DATA: <<~MIR,
      ASSIGN $data = CAST $raw as *mut u8;
      ASSIGN $shared = CAST $data as *const u8;
      ASSIGN $first = { $shared, }: $NN;
      CALL $begin = "transmute"<$NN,*mut u8,>($first, ) goto $END else $PANIC
    MIR
    END: <<~MIR,
      CALL $end = "offset"<*mut u8,usize,>($begin, $len, ) goto $INIT else $PANIC
    MIR
    INIT: <<~MIR,
      ASSIGN $limit = CAST $end as *const u8;
      ASSIGN $marker = { }: $MARKER;
      ASSIGN $iter = { $first, $limit, $marker, }: $ITER;
      GOTO $HEAD
    MIR
    HEAD: <<~MIR,
      ASSIGN $receiver = &mut $iter;
      ASSIGN $current = =(*$receiver).0;
      ASSIGN $curref = &$current;
      CALL $stop = "transmute"<*const u8,$NN,>((*$receiver).1, ) goto $CUR else $PANIC
    MIR
    CUR: <<~MIR,
      ASSIGN $stopref = &$stop;
      CALL $here = "transmute"<$NN,*mut u8,>((*$curref), ) goto $STOP else $PANIC
    MIR
    STOP: <<~MIR,
      CALL $there = "transmute"<$NN,*mut u8,>((*$stopref), ) goto $TEST else $PANIC
    MIR
    TEST: <<~MIR,
      ASSIGN $done = BINOP $here == $there;
      IF $done goto $EXIT else $NEXT
    MIR
    NEXT: <<~MIR,
      ASSIGN $stride = 1 usize;
      CALL $old = "transmute"<$NN,*mut u8,>($current, ) goto $STEP else $PANIC
    MIR
    STEP: <<~MIR,
      CALL $advanced = "offset"<*mut u8,usize,>($old, $stride, ) goto $SAVE else $PANIC
    MIR
    SAVE: <<~MIR,
      ASSIGN $newptr = CAST $advanced as *const u8;
      ASSIGN (*$receiver).0 = { $newptr, }: $NN;
      CALL $element = "transmute"<$NN,*mut u8,>($current, ) goto $REF else $PANIC
    MIR
    REF: <<~MIR
      ASSIGN $readptr = CAST $element as *const u8;
      ASSIGN $item = &(*$readptr);
      ASSIGN $payload = =$item;
      ASSIGN $present = true;
      DROP $receiver;
      GOTO $BODY
    MIR
  }.freeze

  def byte_iter(blocks, start, count)
    values = {start: start, COUNT: count, NN: "ZRG3cE9core0_0_03ptr8non_null7NonNull1gCa",
              WIDE: "ZRG3cE9core0_0_03ptr8non_null7NonNull1gSCa",
              ITER: "ZRG3cE9core0_0_05slice4iter4Iter1gCa", MARKER: "ZRG2cE9core0_0_06marker11PhantomData1gBsCa"}
    match_iter(blocks, BYTE_ITER, values)
  end

  def match_iter(blocks, patterns, values)
    patterns.each do |label, pattern|
      text = blocks[values[label]]
      return unless text
      # Array::iter may reborrow the shared slice before extracting
      # its data and length.
      if label == :start && text.match?(/^\t\tASSIGN var\d+ = &\(\*var\d+\);$/)
        pattern = pattern.sub("ASSIGN $wide", "ASSIGN $view = &(*$slice);\nASSIGN $wide")
                         .gsub("CAST $slice", "CAST $view")
      end
      vars = text.scan(/\bvar\d+\b/)
      edges = text.scan(/(?:goto|else|GOTO) (\d+)/).flatten
      expected = pattern.gsub(/\$([a-zA-Z]+)/) do
        key = $1.to_sym
        next values[key] if [:COUNT, :NN, :WIDE, :ITER, :MARKER].include?(key)
        value = $1 == $1.upcase ? edges.shift : vars.shift
        return unless value && (!values.key?(key) || values[key] == value)
        values[key] = value
      end
      return unless text == expected.lines.map { |line| "\t\t#{line}" }.join.chomp
    end
    values
  end

  def unroll_bytes(blocks, locals)
    blocks.each do |start, text|
      next unless text.include?("MAKEDST ")
      count = text[/MAKEDST var\d+, ([2-8]) usize;/, 1]
      next unless count && (v = byte_iter(blocks, start, count))
      next unless locals.find { |k, _| k == v[:array] }&.last == "[u8; #{count}]"
      body = blocks[v[:BODY]]
      next unless body && blocks[v[:EXIT]]
      read = body.match(/\A\t\tASSIGN (var\d+) = =\(\*#{v[:payload]}\);\n/)
      next unless read && body.lines.size <= 10 && locals.find { |k, _| k == read[1] }&.last == "u8"
      next unless body.lines.last.match?(/\A\t\tCALL .* goto #{v[:HEAD]} else #{v[:PANIC]}\z/)
      next unless blocks[v[:PANIC]] == "\t\tDIVERGE"
      next unless blocks[v[:EXIT]].match?(/\A\t\tASSIGN #{v[:present]} = false;\n\t\tDROP #{v[:receiver]};\n\t\tGOTO \d+\z/)
      private_vars = v.values.grep(/\Avar\d+\z/)
      next unless private_vars.uniq == private_vars
      private_vars -= [v[:array]]
      rest = blocks.except(*BYTE_ITER.keys.map { |k| v[k] }, v[:BODY], v[:EXIT])
      # Do not bypass iterator state that is observable outside next().
      uses = rest.values + [body.delete_prefix(read[0])]
      next if uses.any? do |other|
        other.lines.any? do |line|
          next false if line.strip == "DROP #{v[:iter]};" || line.start_with?("\t\tIF #{v[:present]} goto ")
          !(line.scan(/\bvar\d+\b/) & private_vars).empty?
        end
      end
      first = blocks.keys.map(&:to_i).max + 1
      copies = {start => "\t\tGOTO #{first}"}
      count.to_i.times do |i|
        target = i + 1 == count.to_i ? v[:EXIT] : first + i + 1
        step = body.sub(read[0], "\t\tASSIGN #{read[1]} = =#{v[:array]}[#{i}];\n")
        copies[(first + i).to_s] = step.sub(/ goto \d+ else (\d+)\z/) { " goto #{target} else #{$1}" }
      end
      return copies
    end
    {}
  end
end
