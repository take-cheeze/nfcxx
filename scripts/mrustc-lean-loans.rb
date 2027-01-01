# The loan discipline of the Lean translation (scripts/mrustc-to-lean.rb, docs/notes/mrustc-lean.md): a second check,
# independent of scripts/pathb-borrowck.rb, of the one thing the translation relies on. A reference local is turned
# into the place it points to, which is right only if, while the reference is still to be used, nothing else writes
# that place (nor reads it, for a `&mut`), and no two arguments of a call overlap with one of them `&mut`.
#
# It is stricter than the borrow checker (it refuses a function, it does not diagnose a program), and covers only the
# statements the translator handles.
module MrustcLean
  class Loans
    Access = Struct.new(:root, :fields, :write, :via)

    def initialize(translator, fn, aliases, two_phase)
      @t = translator
      @fn = fn
      @alias = aliases        # reference local => [root, fields]
      @two_phase = two_phase  # reference locals that only read until the call they are made for
      @parents = {}
    end

    def check
      points = build_points
      live = liveness(points)
      points.each_with_index do |pt, i|
        after = live_after(points, live, i)
        # A reference made at this point is no conflict with what makes it.
        made = after - pt[:defs]
        pt[:accesses].each { |a| check_access(a, made) }
        check_call(pt[:args]) if pt[:args]
      end
    end

    private

    def ref_local?(name)
      @t.ref_local?(name)
    end

    def refs_in(text)
      text.scan(/\b(?:var\d+|RETURN)\b/).select { |v| ref_local?(v) }
    end

    def kind(ref)
      @t.ref_parts(ref == "RETURN" ? @fn.ret : @fn.locals[ref])[0]
    end

    # The references a place is reached through, and those they were made from.
    def via(text)
      refs_in(text).flat_map { |r| [r] + ancestors(r) }.uniq
    end

    def ancestors(ref, seen = [])
      (@parents[ref] || []).flat_map { |p| seen.include?(p) ? [] : [p] + ancestors(p, seen + [p]) }
    end

    # One access for each place the text may name.
    def access(text, write)
      @t.places(text).map { |root, fields| Access.new(root, fields, write, via(text)) }
    end

    # A value read: it moves (and so is a write) unless its type is Copy.
    def read(text)
      s = text.strip.sub(/\A=/, "").strip
      return [] if @t.const(s)
      return [] if ref_local?(s)

      @t.places(s).map do |root, fields|
        Access.new(root, fields, @t.moves?(@t.place_type([root, fields])), via(s))
      end
    end

    # One point for each statement and each terminator: what it reads and writes, which references it uses and defines.
    def build_points
      points = []
      first = {}
      order = @fn.blocks.keys.sort
      order.each do |id|
        b = @fn.blocks[id]
        first[id] = points.size
        b.stmts.each { |s| points << stmt_point(s) }
        points << term_point(b.term)
      end
      at = 0
      order.each do |id|
        b = @fn.blocks[id]
        at += b.stmts.size
        points[at][:succ] = points[at][:succ].map { |s| first.fetch(s) }
        b.stmts.size.times { |k| points[at - b.stmts.size + k][:succ] = [at - b.stmts.size + k + 1] }
        at += 1
      end
      points
    end

    def empty_point
      { accesses: [], uses: [], defs: [], succ: [], args: nil }
    end

    def stmt_point(s)
      pt = empty_point
      if (m = s.match(/\ASCOPEEND (.+);\z/))
        m[1].split.each do |v|
          pt[:accesses] << Access.new(v, [], true, []) if @fn.locals[v] && !ref_local?(v)
        end
      elsif (m = s.match(/\ADROP (\S+);\z/))
        d = m[1]
        pt[:accesses] << Access.new(d, [], true, []) if @fn.locals[d] && !ref_local?(d) && @t.moves?(@fn.locals[d])
      elsif (m = s.match(/\AASSIGN (.+?) = (.+);\z/))
        dst = m[1]
        rhs = m[2].strip
        if ref_local?(dst)
          pt[:defs] << dst
          pt[:uses].concat(refs_in(rhs))
          if (b = rhs.match(/\A&(mut )?(.+)\z/))
            @parents[dst] = (@parents[dst] || []) | refs_in(b[2])
            access(b[2], b[1] && !@two_phase.include?(dst) ? true : false).each do |acc|
              acc.via += [dst]  # the new loan itself is no conflict
              pt[:accesses] << acc
            end
          else
            @parents[dst] = (@parents[dst] || []) | refs_in(rhs)
          end
        else
          pt[:uses].concat(refs_in(rhs) + refs_in(dst))
          @t.rvalue_places(rhs).each { |p| pt[:accesses].concat(read(p)) }
          pt[:accesses].concat(access(dst, true))
        end
      end
      pt
    end

    def term_point(t)
      pt = empty_point
      case t
      when /\AGOTO (\d+)\z/ then pt[:succ] = [$1.to_i]
      when /\AIF (.+) goto (\d+) else (\d+)\z/
        cond = $1
        pt[:succ] = [$2.to_i, $3.to_i]
        pt[:uses].concat(refs_in(cond))
        pt[:accesses].concat(read(cond))
      when /\ACALL /
        dst, sym, args, nxt = @t.call_parts(t)
        pt[:succ] = [nxt] unless @t.diverges?(sym)
        pt[:args] = []
        args.each do |raw|
          a = raw.sub(/\A=/, "").strip
          next if @t.const(a)
          pt[:uses].concat(refs_in(a))
          ty = @t.operand_decl_type(a)
          found =
            if ty && (r = @t.ref_parts(ty))
              @t.ref_places(a).map { |root, fields| Access.new(root, fields, r[0] == :mut, via(a) + [a] + ancestors(a)) }
            else
              read(a)
            end
          pt[:accesses].concat(found)
          pt[:args] << found
        end
        if ref_local?(dst)
          pt[:defs] << dst
          @parents[dst] = (@parents[dst] || []) | pt[:uses]
        else
          pt[:uses].concat(refs_in(dst))
          pt[:accesses].concat(access(dst, true))
        end
      when "RETURN" then pt[:uses] << "RETURN" if ref_local?("RETURN")
      end
      pt
    end

    def liveness(points)
      live = Array.new(points.size) { [] }
      changed = true
      while changed
        changed = false
        (points.size - 1).downto(0) do |i|
          now = points[i][:uses] | (live_after(points, live, i) - points[i][:defs])
          if now.sort != live[i].sort
            live[i] = now
            changed = true
          end
        end
      end
      live
    end

    def live_after(points, live, i)
      points[i][:succ].flat_map { |s| live[s] }.uniq
    end

    def overlap?(a_root, a_fields, b_root, b_fields)
      n = [a_fields.size, b_fields.size].min
      a_root == b_root && a_fields.first(n) == b_fields.first(n)
    end

    # A loan is live while its reference, or one made from it, is still to be used.
    def check_access(acc, after)
      after.flat_map { |r| [r] + ancestors(r) }.uniq.each do |loan|
        next if acc.via.include?(loan)

        (@alias[loan] || []).each do |target|
          next unless overlap?(acc.root, acc.fields, target[0], target[1])
          next unless acc.write || (kind(loan) == :mut && !@two_phase.include?(loan))

          MrustcLean.refuse("#{acc.write ? 'a write' : 'a read'} of #{acc.root} while the reference #{loan} to it is in use")
        end
      end
    end

    def check_call(args)
      args.combination(2) do |x, y|
        x.product(y).each do |a, b|
          next unless (a.write || b.write) && overlap?(a.root, a.fields, b.root, b.fields)

          MrustcLean.refuse("two arguments of one call overlap in #{a.root}, and one is written")
        end
      end
    end
  end
end
