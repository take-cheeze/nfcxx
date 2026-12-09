# frozen_string_literal: false
# Translation validation of uopgen's programs (docs/notes/uop-validate.md), after PolCert (arXiv 2612.08368): the generator is an
# untrusted optimizer, and this file checks what it emitted, not what it meant to emit.
#
# A program's shapes are static, so every loop nest is finite. The checker executes the emitted C (the body of nfcuop_run) abstractly:
# integers (indexes, loop variables) are computed exactly, and data is replaced by the identity of the values it was computed from.
# Each element written by a kernel is an instance; its token is "buffer[element]", and every byte of memory holds the token of the
# value in it (an input element's own token at the start, nothing for memory not yet written). A load yields the tokens of the bytes
# it reads; an operation the union of its operands'; a store records, for its instance, the tokens it was computed from (its
# dependences). A vector is 32 lanes of tokens, so a lane that reads the wrong row is seen as such.
#
# The program is then compared with the reference program: the same graph rendered with no options and no vectors (scalar loops in
# graph order, the source program of the polyhedral pipeline). The two are equivalent, up to the operations themselves, when
#   1. each kernel writes each element of its output exactly once (the alignment of instances is one to one, and complete);
#   2. each instance read the same tokens as its counterpart (every flow dependence is preserved: no stale, clobbered or unwritten
#      value, no wrong row, lane or copy half; anti and output dependences show up here too, as a clobbered token);
#   3. the outputs end holding the same tokens (the last writer of each output byte is the same).
# The operations are not compared: that is the job of the bit-exact runs (tests/uop/test_hexagon.cpp). What is checked is the
# schedule: tiling, the vector loops and their scalar tails, the double-buffered copies, the VTCM staging, the arena placement.
#
# Copies (nfc_dma_start) are asynchronous here, as on a device with the user DMA engine: the destination is in flight from the start
# to the next nfc_dma_wait, and reading it then, or writing to the source or the destination, is an error. The copy lands at the
# wait. So a schedule that passes is right for the engine, not only for the copy shim, whatever the inputs.
#
# Static shapes make each check a finite enumeration; the price is time: about a second per million element reads.
require "set"
require_relative "render"

module UopGen
  module Validate
    class Unsupported < StandardError; end

    LANES = K_LANES
    TYPES = { "void" => 0, "char" => 1, "int8_t" => 1, "uint8_t" => 1, "int" => 4, "unsigned" => 4, "int32_t" => 4, "uint32_t" => 4,
              "float" => 4, "int64_t" => 8, "uint64_t" => 8, "double" => 8, "long" => 8, "nfc_vi32" => 128, "nfc_vu32" => 128 }.freeze
    QUALS = %w[const static volatile signed].freeze
    INT_CONSTS = { "INT32_MIN" => -2**31, "INT32_MAX" => 2**31 - 1, "INT64_MIN" => -2**63, "INT64_MAX" => 2**63 - 1 }.freeze
    EMPTY = Set.new.freeze

    # ---- values ----

    # A pointer: a region, a byte offset in it, the size of the element it points to, and the logical buffer it was declared as
    # (o0, tmp1, in_0) with that buffer's start, so that a store names its element.
    Ptr = Struct.new(:region, :off, :esize, :label, :lbase) do
      def +(n) = Ptr.new(region, off + n * esize, esize, label, lbase)
    end
    # data: the tokens it was computed from
    Data = Struct.new(:toks)
    # a vector: one token set per lane
    Vec = Struct.new(:lanes)

    def self.toks(v)
      case v
      when Data then v.toks
      when Integer, Float, nil then EMPTY
      when Vec then v.lanes.reduce(Set.new) { |a, l| a | l }
      else raise Unsupported, "data from a pointer"
      end
    end

    # ---- C subset: tokens, then a tree ----

    TOKEN = %r{
      (?<num>0[xX][0-9a-fA-F]*\.?[0-9a-fA-F]*(?:[pP][-+]?\d+)?[uUlLfF]*|\d+\.?\d*(?:[eE][-+]?\d+)?[uUlLfF]*)
      |(?<id>[A-Za-z_]\w*)
      |(?<op><<=|>>=|\+\+|--|->|&&|\|\||<=|>=|==|!=|<<|>>|\+=|-=|\*=|/=|%=|&=|\|=|\^=|[-+*/%<>=!&|^~?:;,.(){}\[\]])
    }x

    def self.lex(src)
      src = src.gsub(/^#if defined\(NFC_\w+_TEST\)\n.*?^#endif\n/m, "")   # the tests' stand-ins: not defined here
      src = src.gsub(%r{/\*.*?\*/}m, " ").gsub(%r{//[^\n]*}, "").lines.reject { |l| l.lstrip.start_with?("#") }.join
      out = []
      src.scan(TOKEN) { out << Regexp.last_match[0] }
      out
    end

    class Parser
      def initialize(toks)
        @t = toks
        @p = 0
      end

      def peek(k = 0) = @t[@p + k]
      def take = @t[@p].tap { @p += 1 }

      def want(s)
        got = take
        raise Unsupported, "expected #{s}, got #{got.inspect} near #{@t[[@p - 6, 0].max, 12].join(" ")}" unless got == s
      end

      def done? = @p >= @t.size

      def type_start?(k = 0)
        tk = peek(k)
        TYPES.key?(tk) || QUALS.include?(tk)
      end

      # [base type, pointer depth]
      def type_name
        base = nil
        while type_start?
          tk = take
          next if QUALS.include?(tk)
          base = base == "long" && tk == "long" ? "long" : (base && tk == "int" ? base : tk)
        end
        stars = 0
        while peek == "*" || peek == "const"
          stars += 1 if take == "*"
        end
        [base, stars]
      end

      def block
        want("{")
        body = []
        body << statement until peek == "}"
        want("}")
        [:block, body]
      end

      def statement
        case peek
        when "{" then block
        when ";" then take; [:nop]
        when "for"
          take
          want("(")
          init = peek == ";" ? [:nop] : simple
          want(";")
          cond = peek == ";" ? nil : expr
          want(";")
          step = peek == ")" ? nil : expr
          want(")")
          [:for, init, cond, step, statement]
        when "if"
          take
          want("(")
          c = expr
          want(")")
          th = statement
          el = nil
          if peek == "else"
            take
            el = statement
          end
          [:if, c, th, el]
        when "goto"
          take
          l = take
          want(";")
          [:goto, l]
        when "return"
          take
          e = peek == ";" ? nil : expr
          want(";")
          [:return, e]
        else
          if peek =~ /\A[A-Za-z_]\w*\z/ && peek(1) == ":" && !type_start?
            l = take
            take
            return [:label, l]
          end
          s = simple
          want(";")
          s
        end
      end

      # a declaration (with its initializers) or an expression
      def simple
        return [:expr, expr] unless type_start? && !(peek == "(")
        base, stars = type_name
        decls = []
        loop do
          s = stars
          while peek == "*"
            take
            s += 1
          end
          name = take
          raise Unsupported, "array declaration of #{name}" if peek == "["
          init = nil
          if peek == "="
            take
            init = assign
          end
          decls << [name, base, s, init]
          break unless peek == ","
          take
        end
        [:decl, decls]
      end

      def expr
        e = assign
        while peek == ","
          take
          e = [:comma, e, assign]
        end
        e
      end

      ASSIGN = %w[= += -= *= /= %= &= |= ^= <<= >>=].freeze

      def assign
        l = cond
        if ASSIGN.include?(peek)
          op = take
          return [:assign, op, l, assign]
        end
        l
      end

      def cond
        c = binary(0)
        return c unless peek == "?"
        take
        a = expr
        want(":")
        [:cond, c, a, cond]
      end

      PREC = [%w[||], %w[&&], %w[|], %w[^], %w[&], %w[== !=], %w[< <= > >=], %w[<< >>], %w[+ -], %w[* / %]].freeze

      def binary(level)
        return unary if level == PREC.size
        l = binary(level + 1)
        while PREC[level].include?(peek)
          op = take
          l = [:bin, op, l, binary(level + 1)]
        end
        l
      end

      def unary
        case peek
        when "-", "!", "~", "&", "*", "+"
          op = take
          [:un, op, unary]
        when "++", "--"
          op = take
          [:preinc, op, unary]
        when "("
          if type_start?(1)
            take
            base, stars = type_name
            want(")")
            [:cast, base, stars, unary]
          else
            postfix
          end
        when "sizeof"
          take
          want("(")
          raise Unsupported, "sizeof of an expression" unless type_start?
          base, stars = type_name
          want(")")
          [:num, stars.positive? ? 8 : TYPES.fetch(base)]
        else postfix
        end
      end

      def postfix
        e = primary
        loop do
          case peek
          when "["
            take
            i = expr
            want("]")
            e = [:index, e, i]
          when "("
            take
            args = []
            until peek == ")"
              args << assign
              take if peek == ","
            end
            want(")")
            e = [:call, e, args]
          when "++", "--"
            e = [:postinc, take, e]
          else return e
          end
        end
      end

      def primary
        tk = take
        case tk
        when "("
          e = expr
          want(")")
          e
        when /\A0[xX][0-9a-fA-F]*\.[0-9a-fA-F]*|\A0[xX][0-9a-fA-F]+[pP]|\A\d+\.|\A\d+[eE]|[fF]\z/
          [:float]
        when /\A0[xX]/ then [:num, tk.sub(/[uUlL]+\z/, "").to_i(16)]
        when /\A\d/ then [:num, tk.sub(/[uUlL]+\z/, "").to_i]
        when /\A[A-Za-z_]/ then [:var, tk]
        else raise Unsupported, "unexpected #{tk.inspect}"
        end
      end
    end

    # ---- the abstract machine ----

    class Fail < StandardError; end

    # The memory of one run: region name -> one token (an Integer id) per byte, nil before any write, :flight while a copy is under way.
    class Machine
      attr_reader :writes, :errors, :order, :tokens, :regions, :stats

      def initialize(source, graph, vtcm: false, fuel: 200_000_000)
        @src = source
        @g = graph
        @fuel = fuel
        @tokens = []
        @tok_id = {}
        @regions = {}
        @writes = {}        # [kernel, label, element] -> [count, Set of tokens, versions]
        @order = {}         # the instances in the order of their (last) stores
        @errors = []
        @pending = []       # copies started and not waited for: [dst region, dst off, src region, src off, bytes, start site]
        @kernel = -1
        @stats = Hash.new(0)
        @vtcm = vtcm
        @site = "start"
      end

      def tok(name)
        @tok_id[name] ||= (@tokens << name; @tokens.size - 1)
      end

      def error(msg)
        @errors << "#{msg} (#{@site})" if @errors.size < 50
        @stats[:errors] += 1
      end

      def region(name, bytes)
        @regions[name] = Array.new(bytes)
      end

      def setup
        # file-scope arrays: static T name[N] (the arena, the copies, the packed operands)
        esize = {}
        @src.scan(/^static\s+(?:const\s+)?(\w+)\s+(\w+)\[(\d+)\]/) do |t, n, k|
          next unless TYPES.key?(t)
          region(n, k.to_i * TYPES[t])
          esize[n] = TYPES[t]
        end
        need = @src[/#define NFC_VTCM_NEED (\d+)/, 1].to_i
        vars = @g.nodes.select { |u| u.op == "VAR" }.to_h { |u| [u.name, u] }
        ins = @g.inputs.each_with_index.map do |name, k|
          u = vars.fetch(name)
          bytes = UopGen::BYTES[u.dtype]
          r = region("in#{k}", UopGen.numel(u.shape) * bytes)
          UopGen.numel(u.shape).times { |e| bytes.times { |b| r[e * bytes + b] = tok("in_#{k}[#{e}]") } }
          Ptr.new("in#{k}", 0, 1, nil, 0)
        end
        outs = @g.roots.each_with_index.map do |u, k|
          region("out#{k}", UopGen.numel(u.shape) * UopGen::BYTES[u.dtype])
          Ptr.new("out#{k}", 0, 1, nil, 0)
        end
        @globals = { "in" => ins, "out" => outs, "nfc_vtcm" => 0, "nfc_vtcm_bytes" => 0, "NAN" => 0.0, "INFINITY" => 0.0 }
        INT_CONSTS.each { |k, v| @globals[k] = v }
        @regions.each_key { |n| @globals[n] = Ptr.new(n, 0, esize[n], nil, 0) if esize[n] }
        if @vtcm && need.positive?
          region("vtcm", need)
          @globals["nfc_vtcm"] = Ptr.new("vtcm", 0, 1, nil, 0)
          @globals["nfc_vtcm_bytes"] = need
        end
        @globals["NFC_VTCM_NEED"] = need
      end

      def run
        setup
        at = @src.index("int nfcuop_run(") or raise Unsupported, "no nfcuop_run"
        body = Validate.lex(@src[at..])
        body.shift until body.first == "{"
        p = Parser.new(body)
        tree = p.block
        @scopes = [@globals, {}]
        catch(:return) do
          tree[1].each do |st|
            if st[0] == :block
              @kernel += 1
              @site = "kernel #{@kernel}"
            end
            exec(st)
          end
        end
        error("copies never waited for") unless @pending.empty?
        finish_versions
        self
      rescue Fail => e
        error(e.message)
        self
      end

      # The last part of a resumed instance holds its value: it takes the instance's own name, and the first part a part's name.
      def finish_versions
        @writes.each do |key, w|
          next if w[2].zero?
          name = "#{key[1]}[#{key[2]}]"
          first = @tok_id[name]
          last = @tok_id["#{name}~#{w[2]}"]
          @tokens[first] = "#{name}~0"
          @tokens[last] = name
        end
      end

      # ---- memory ----

      def bytes_of(ptr, n)
        r = @regions[ptr.region] or raise Unsupported, "unknown region #{ptr.region}"
        if ptr.off.negative? || ptr.off + n > r.size
          raise Fail, "access of #{n} byte(s) at #{ptr.region}+#{ptr.off}, outside its #{r.size} byte(s)"
        end
        r
      end

      def read(ptr, n)
        r = bytes_of(ptr, n)
        @stats[:reads] += 1
        @fuel -= 1
        raise Fail, "out of fuel" if @fuel.negative?
        out = Set.new
        n.times do |b|
          t = r[ptr.off + b]
          if t.nil?
            error("read of #{ptr.region}+#{ptr.off + b}, never written")
          elsif t == :flight
            error("read of #{ptr.region}+#{ptr.off + b} while a copy into it is under way (no wait since its start)")
          else
            out << t
          end
        end
        out
      end

      def check_pending(ptr, n, what)
        @pending.each do |dr, doff, sr, soff, len, site|
          if (dr == ptr.region && ptr.off < doff + len && doff < ptr.off + n) || (sr == ptr.region && ptr.off < soff + len && soff < ptr.off + n)
            error("#{what} #{ptr.region}+#{ptr.off} overlaps a copy under way (started at #{site})")
          end
        end
      end

      # a store of an instance: its tokens become its dependences, and its own token goes into memory
      def store(ptr, n, deps)
        r = bytes_of(ptr, n)
        raise Fail, "store into #{ptr.region}+#{ptr.off}, which no output or intermediate names" unless ptr.label
        check_pending(ptr, n, "store into")
        e, rem = (ptr.off - ptr.lbase).divmod(ptr.esize)
        raise Fail, "misaligned store into #{ptr.label}" unless rem.zero?
        key = [@kernel, ptr.label, e]
        name = "#{ptr.label}[#{e}]"
        w = (@writes[key] ||= [0, nil, 0])
        cur = w[0].positive? && @tok_id[w[2].zero? ? name : "#{name}~#{w[2]}"]
        if cur && deps.include?(cur)
          # a partial sum resumed (--vtcm chunks: each chunk adds to what the chunk before stored): one instance, whose
          # dependences are those of all its parts. Each part has its own token, so a read of a part other than the last (by
          # the instance itself, or by anything else) is a dependence the reference does not have; finish renames the last.
          w[1] = w[1] | (deps - [cur])
          w[2] += 1
          name = "#{name}~#{w[2]}"
        else
          w[0] += 1
          w[1] = deps
        end
        @order.delete(key)
        @order[key] = true
        t = tok(name)
        n.times { |b| r[ptr.off + b] = t }
        @stats[:stores] += 1
      end

      def copy_now(dst, src, n)
        s = bytes_of(src, n)
        d = bytes_of(dst, n)
        n.times do |b|
          t = s[src.off + b]
          error("copy of #{src.region}+#{src.off + b}, never written") if t.nil?
          error("copy of #{src.region}+#{src.off + b} while a copy into it is under way") if t == :flight
          d[dst.off + b] = t
        end
      end

      def dma_start(dst, src, n)
        bytes_of(src, n)
        d = bytes_of(dst, n)
        check_pending(dst, n, "copy into")
        check_pending(src, n, "copy from")
        snapshot = @regions[src.region][src.off, n]
        @pending << [dst.region, dst.off, src.region, src.off, n, @site, snapshot]
        n.times { |b| d[dst.off + b] = :flight }
        @stats[:copies] += 1
      end

      def dma_wait
        @pending.each do |dr, doff, sr, soff, n, _site, snap|
          n.times do |b|
            t = snap[b]
            error("copy of #{sr}+#{soff + b}, never written") if t.nil?
            @regions[dr][doff + b] = t
          end
        end
        @pending.clear
      end

      # ---- statements ----

      def lookup(name)
        @scopes.reverse_each { |s| return s if s.key?(name) }
        raise Unsupported, "unknown name #{name}"
      end

      def exec(st)
        case st[0]
        when :block
          @scopes.push({})
          begin
            st[1].each { |s| exec(s) }
          ensure
            @scopes.pop
          end
        when :nop, :label then nil
        when :decl
          st[1].each do |name, base, stars, init|
            v = init ? eval(init) : nil
            if stars.positive?
              raise Unsupported, "pointer #{name} from #{v.inspect}" unless v.is_a?(Ptr) || v.nil?
              if v
                v = Ptr.new(v.region, v.off, TYPES.fetch(base) || 1, v.label, v.lbase)
                v = Ptr.new(v.region, v.off, v.esize, name, v.off) if name.match?(/\A(o|tmp)\d+\z/)
              end
            end
            @scopes.last[name] = v
          end
        when :expr then eval(st[1])
        when :if
          c = eval(st[1])
          raise Unsupported, "a condition on data" unless c.is_a?(Integer)
          if c != 0 then exec(st[2])
          elsif st[3] then exec(st[3])
          end
        when :for
          @scopes.push({})
          begin
            exec(st[1])
            loop do
              if st[2]
                c = eval(st[2])
                raise Unsupported, "a loop condition on data" unless c.is_a?(Integer)
                break if c.zero?
              end
              exec(st[4])
              eval(st[3]) if st[3]
            end
          ensure
            @scopes.pop
          end
        when :goto then raise Fail, "goto #{st[1]} taken (rc set)"
        when :return then throw :return
        else raise Unsupported, "statement #{st[0]}"
        end
      end

      # ---- expressions ----

      def arith(op, a, b)
        if a.is_a?(Integer) && b.is_a?(Integer)
          case op
          when "+" then a + b
          when "-" then a - b
          when "*" then a * b
          when "/" then b.zero? ? (raise Fail, "division by zero in index arithmetic") : (a.abs / b.abs) * (a * b <=> 0)
          when "%" then b.zero? ? (raise Fail, "division by zero in index arithmetic") : a - (a.abs / b.abs) * (a * b <=> 0) * b
          when "<<" then a << b
          when ">>" then a >> b
          when "&" then a & b
          when "|" then a | b
          when "^" then a ^ b
          when "<" then a < b ? 1 : 0
          when "<=" then a <= b ? 1 : 0
          when ">" then a > b ? 1 : 0
          when ">=" then a >= b ? 1 : 0
          when "==" then a == b ? 1 : 0
          when "!=" then a != b ? 1 : 0
          end
        elsif a.is_a?(Ptr) && b.is_a?(Integer) && op == "+" then a + b
        elsif a.is_a?(Ptr) && b.is_a?(Integer) && op == "-" then a + -b
        elsif a.is_a?(Integer) && b.is_a?(Ptr) && op == "+" then b + a
        elsif a.is_a?(Ptr) || b.is_a?(Ptr) then raise Unsupported, "#{op} on a pointer"
        elsif a.is_a?(Vec) || b.is_a?(Vec) then lanewise([a, b])
        else Data.new(Validate.toks(a) | Validate.toks(b))
        end
      end

      def lanewise(args)
        Vec.new(Array.new(LANES) do |l|
          args.reduce(Set.new) { |s, a| s | (a.is_a?(Vec) ? a.lanes[l] : Validate.toks(a)) }
        end)
      end

      def lvalue_set(e, v)
        case e[0]
        when :var then lookup(e[1])[e[1]] = v
        when :index
          p = eval(e[1])
          i = eval(e[2])
          raise Unsupported, "store through #{p.inspect}" unless p.is_a?(Ptr) && i.is_a?(Integer)
          q = p + i
          raise Unsupported, "a vector stored as an element" if v.is_a?(Vec)
          store(q, q.esize, Validate.toks(v))
        else raise Unsupported, "assignment to #{e[0]}"
        end
      end

      def eval(e)
        case e[0]
        when :num then e[1]
        when :float then 0.0
        when :var then lookup(e[1])[e[1]]
        when :comma then eval(e[1]); eval(e[2])
        when :cond
          c = eval(e[1])
          return eval(c != 0 ? e[2] : e[3]) if c.is_a?(Integer)
          a = eval(e[2])
          b = eval(e[3])
          a.is_a?(Vec) || b.is_a?(Vec) ? lanewise([c, a, b]) : Data.new(Validate.toks(c) | Validate.toks(a) | Validate.toks(b))
        when :bin
          op = e[1]
          if op == "&&" || op == "||"
            a = eval(e[2])
            raise Unsupported, "#{op} on data" unless a.is_a?(Integer)
            return 0 if op == "&&" && a.zero?
            return 1 if op == "||" && !a.zero?
            b = eval(e[3])
            raise Unsupported, "#{op} on data" unless b.is_a?(Integer)
            return b.zero? ? 0 : 1
          end
          arith(op, eval(e[2]), eval(e[3]))
        when :un
          case e[1]
          when "&"
            x = e[2]
            raise Unsupported, "address of #{x[0]}" unless x[0] == :index
            p = eval(x[1])
            i = eval(x[2])
            raise Unsupported, "address in #{p.inspect}" unless p.is_a?(Ptr) && i.is_a?(Integer)
            p + i
          when "*" then raise Unsupported, "dereference"
          else
            v = eval(e[2])
            return v if e[1] == "+"
            return 0 if e[1] == "!" && v.is_a?(Ptr)   # a pointer the program got is never null here
            if v.is_a?(Integer)
              { "-" => -v, "!" => v.zero? ? 1 : 0, "~" => ~v }[e[1]]
            else
              v.is_a?(Vec) ? v : Data.new(Validate.toks(v))
            end
          end
        when :cast
          v = eval(e[3])
          if e[2].positive?
            raise Unsupported, "cast of #{v.inspect} to a pointer" unless v.is_a?(Ptr)
            Ptr.new(v.region, v.off, TYPES.fetch(e[1]) || 1, v.label, v.lbase)
          elsif e[1] == "float" || e[1] == "double"
            v.is_a?(Integer) ? Data.new(EMPTY) : v
          else v
          end
        when :assign
          op = e[1]
          v = eval(e[3])
          v = arith(op.chomp("="), eval(e[2]), v) unless op == "="
          lvalue_set(e[2], v)
          v
        when :postinc, :preinc
          old = eval(e[2])
          lvalue_set(e[2], old + (e[1] == "++" ? 1 : -1))
          e[0] == :postinc ? old : old + (e[1] == "++" ? 1 : -1)
        when :index
          p = eval(e[1])
          i = eval(e[2])
          return p[i] if p.is_a?(Array)   # in[k], out[k]
          raise Unsupported, "index of #{p.inspect}" unless p.is_a?(Ptr) && i.is_a?(Integer)
          q = p + i
          Data.new(read(q, q.esize))
        when :call then call(e[1], e[2])
        else raise Unsupported, "expression #{e[0]}"
        end
      end

      def ptr_arg(a)
        p = eval(a)
        raise Unsupported, "pointer argument #{p.inspect}" unless p.is_a?(Ptr)
        p
      end

      def int_arg(a)
        v = eval(a)
        raise Unsupported, "integer argument #{v.inspect}" unless v.is_a?(Integer)
        v
      end

      def call(f, args)
        raise Unsupported, "call through #{f.inspect}" unless f[0] == :var
        name = f[1]
        case name
        when "nfc_vld", "nfc_vlda"
          p = ptr_arg(args[0])
          Vec.new(Array.new(LANES) { |l| read(Ptr.new(p.region, p.off + 4 * l, 4, p.label, p.lbase), 4) })
        when "nfc_vst", "nfc_vsta"
          p = ptr_arg(args[0])
          v = eval(args[1])
          raise Unsupported, "nfc_vst of #{v.class}" unless v.is_a?(Vec)
          LANES.times { |l| store(Ptr.new(p.region, p.off + 4 * l, 4, p.label, p.lbase), 4, v.lanes[l]) }
          nil
        when "nfc_vsplat" then Vec.new(Array.new(LANES, Validate.toks(eval(args[0]))))
        when "nfc_ld4", "nfc_ld4a" then Data.new(read(ptr_arg(args[0]), 4))
        when "nfc_asum"
          p = ptr_arg(args[0])
          Data.new(read(p, int_arg(args[1])))
        when "nfc_pack4"
          dst = ptr_arg(args[0])
          src = ptr_arg(args[1])
          stride = int_arg(args[2])
          n = int_arg(args[3])
          check_pending(dst, 4 * n, "pack into")
          n.times do |c|
            4.times do |q|
              s = Ptr.new(src.region, src.off + q * stride + c, 1, nil, 0)
              copy_now(Ptr.new(dst.region, dst.off + c * 4 + q, 1, nil, 0), s, 1)
            end
          end
          nil
        when "nfc_dma_start"
          dma_start(ptr_arg(args[0]), ptr_arg(args[1]), int_arg(args[2]))
          nil
        when "nfc_dma_wait"
          dma_wait
          nil
        when "memcpy", "__builtin_memcpy"
          dst = ptr_arg(args[0])
          src = ptr_arg(args[1])
          n = int_arg(args[2])
          check_pending(dst, n, "memcpy into")
          check_pending(src, n, "memcpy from")
          copy_now(dst, src, n)
          nil
        when "nfc_l2fetch"
          args.each { |a| eval(a) }   # a hint: no value depends on it
          nil
        when "malloc"
          n = int_arg(args[0])
          region("heap", n)
          Ptr.new("heap", 0, 1, nil, 0)
        when "free", "nfcuop_set_vtcm" then nil
        else
          vals = args.map { |a| eval(a) }
          if vals.any?(Vec) || name.start_with?("nfc_v")
            lanewise(vals)
          else
            vals.each { |v| raise Unsupported, "#{name} of a pointer" if v.is_a?(Ptr) }
            Data.new(vals.reduce(Set.new) { |s, v| s | Validate.toks(v) })
          end
        end
      end
    end

    # ---- the comparison ----

    Report = Struct.new(:ok, :errors, :stats, :ref, :runs) do
      def to_s
        head = ok ? "ok" : "FAILED"
        s = +"#{head}: #{stats.map { |k, v| "#{k} #{v}" }.join(", ")}\n"
        errors.each { |e| s << "  #{e}\n" }
        s
      end
    end

    def self.render(graph, target, opts)
      Renderer.new(graph, target: target, **opts).run.source
    end

    # The reference program: scalar loops in graph order.
    def self.reference(graph, target)
      render(graph, target, target == "hexagon" ? { vector: false } : {})
    end

    def self.describe(key) = "kernel #{key[0]} #{key[1]}[#{key[2]}]"

    # Compare run b (the program checked) with run a (the reference). Errors are strings.
    def self.compare(a, b, what)
      errs = []
      b.errors.each { |e| errs << "#{what}: #{e}" }
      a.errors.each { |e| errs << "reference: #{e}" }
      names_a = a.tokens
      names_b = b.tokens
      deps = ->(m, set) { set.map { |t| m[t] }.sort }
      b.writes.each do |key, (count, _)|
        errs << "#{what}: #{describe(key)} written #{count} times" if count != 1
      end
      (a.writes.keys - b.writes.keys).first(5).each { |k| errs << "#{what}: #{describe(k)} never written (the reference writes it)" }
      (b.writes.keys - a.writes.keys).first(5).each { |k| errs << "#{what}: #{describe(k)} written, and the reference does not write it" }
      bad = 0
      a.writes.each do |key, (_, da)|
        next unless (wb = b.writes[key])
        x = deps[names_a, da]
        y = deps[names_b, wb[1]]
        next if x == y
        bad += 1
        next if bad > 5
        miss = (x - y).first(4)
        extra = (y - x).first(4)
        errs << "#{what}: #{describe(key)} computed from the wrong values: missing #{miss.join(" ")}#{(x - y).size > 4 ? " ..." : ""}; extra #{extra.join(" ")}#{(y - x).size > 4 ? " ..." : ""}"
      end
      errs << "#{what}: #{bad - 5} more instance(s) computed from the wrong values" if bad > 5
      a.regions.each_key do |r|
        next unless r.start_with?("out")
        ra = a.regions[r]
        rb = b.regions[r]
        ra.each_index do |i|
          ta = ra[i].is_a?(Integer) ? names_a[ra[i]] : ra[i].inspect
          tb = rb[i].is_a?(Integer) ? names_b[rb[i]] : rb[i].inspect
          next if ta == tb
          errs << "#{what}: output #{r[3..]} byte #{i} ends holding #{tb}, the reference #{ta}"
          break
        end
      end
      errs
    end

    # Validate the program `opts` render (the Renderer's keyword options) against the reference. Raises Unsupported for a program
    # this checker cannot read. --dma=udma has the shim's call sites (its descriptors are inside nfc_dma_start), so it is checked so.
    def self.check(graph, target: "hexagon", opts: {}, source: nil)
      ref = Machine.new(reference(graph, target), graph).run
      src = source || render(graph, target, opts)
      runs = [Machine.new(src, graph, vtcm: false).run]
      runs << Machine.new(src, graph, vtcm: true).run if src.include?("nfc_vtcm_bytes >=")
      errs = []
      runs.each_with_index { |m, k| errs.concat(compare(ref, m, k.zero? ? "program" : "program with VTCM")) }
      stats = { instances: ref.writes.size }
      stats[:reads] = runs.sum { |m| m.stats[:reads] }
      stats[:copies] = runs.sum { |m| m.stats[:copies] }
      Report.new(errs.empty?, errs, stats, ref, runs)
    end

    # The instance traces for the Lean checker (lean/NfcxxIR/Poly.lean; docs/notes/uop-validate.md): the reference's instances and the
    # program's, each "id: writes | reads" with locations as numbers. An instance is a kernel's element; it writes its own location
    # and reads its dependences' locations (logical: the token's name, so a copy reads what it copied).
    def self.trace(report)
      ids = {}
      locs = {}
      id = ->(k) { ids[k] ||= ids.size }
      loc = ->(n) { locs[n] ||= locs.size }
      out = +""
      [["source", report.ref], ["target", report.runs[0]]].each do |label, m|
        out << "#{label} #{m.order.size}\n"
        m.order.each_key do |key|
          deps = m.writes[key][1].map { |t| loc[m.tokens[t]] }.sort
          out << "#{id[key]} #{loc["#{key[1]}[#{key[2]}]"]} | #{deps.join(" ")}\n"
        end
      end
      out
    end
  end
end
