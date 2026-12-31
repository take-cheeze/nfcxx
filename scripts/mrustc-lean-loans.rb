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
        pt[:accesses].each { |a| check_access(a, after) }
        check_call(pt[:args]) if pt[:args]
      end
    end

    private

    def ref_local?(name)
      (ty = @fn.locals[name]) && @t.ref_parts(ty) ? true : false
    end

    def refs_in(text)
      text.scan(/\bvar\d+\b/).select { |v| ref_local?(v) }
    end

    def kind(ref)
      @t.ref_parts(@fn.locals[ref])[0]
    end

    # The references a place is reached through, and those they were made from.
    def via(text)
      refs_in(text).flat_map { |r| [r] + ancestors(r) }.uniq
    end

    def ancestors(ref, seen = [])
      (@parents[ref] || []).flat_map { |p| seen.include?(p) ? [] : [p] + ancestors(p, seen + [p]) }
    end

    def access(text, write)
      root, fields = @t.place(text)
      Access.new(root, fields, write, via(text))
    end

    # A value read: it moves (and so is a write) unless its type is Copy.
    def read(text)
      s = text.strip.sub(/\A=/, "").strip
      return nil if @t.const(s)
      return nil if ref_local?(s)
      root, fields = @t.place(s)
      Access.new(root, fields, @t.moves?(@t.place_type([root, fields])), via(s))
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
            @parents[dst] = refs_in(b[2])
            acc = access(b[2], b[1] && !@two_phase.include?(dst) ? true : false)
            acc.via += [dst]  # the new loan itself is no conflict
            pt[:accesses] << acc
          else
            @parents[dst] = refs_in(rhs)
          end
        else
          pt[:uses].concat(refs_in(rhs) + refs_in(dst))
          @t.rvalue_places(rhs).each { |p| (a = read(p)) && pt[:accesses] << a }
          pt[:accesses] << access(dst, true)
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
        (a = read(cond)) && pt[:accesses] << a
      when /\ACALL /
        dst, sym, args, nxt = @t.call_parts(t)
        pt[:succ] = [nxt] unless @t.diverges?(sym)
        pt[:args] = []
        args.each do |raw|
          a = raw.sub(/\A=/, "").strip
          next if @t.const(a)
          pt[:uses].concat(refs_in(a))
          ty = @t.operand_decl_type(a)
          if ty && (r = @t.ref_parts(ty))
            root, fields = @t.place_ref(a)
            acc = Access.new(root, fields, r[0] == :mut, via(a) + [a] + ancestors(a))
            pt[:accesses] << acc
            pt[:args] << acc
          elsif (acc = read(a))
            pt[:accesses] << acc
            pt[:args] << acc
          end
        end
        pt[:uses].concat(refs_in(dst))
        pt[:accesses] << access(dst, true) unless ref_local?(dst)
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
        target = @alias[loan] or next
        next unless overlap?(acc.root, acc.fields, target[0], target[1])
        mutable = kind(loan) == :mut && !@two_phase.include?(loan)
        next unless acc.write || mutable
        MrustcLean.refuse("#{acc.write ? 'a write' : 'a read'} of #{acc.root} while the reference #{loan} to it is in use")
      end
    end

    def check_call(args)
      args.combination(2) do |a, b|
        next unless (a.write || b.write) && overlap?(a.root, a.fields, b.root, b.fields)
        MrustcLean.refuse("two arguments of one call overlap in #{a.root}, and one is written")
      end
    end
  end
end
