# Contract specification parser for `.proof` files and in-source annotations.
module PathbProof
  module Spec
    class Expr; end

    Num = Struct.new(:value)
    Real = Struct.new(:value)
    Ref = Struct.new(:name)
    Unary = Struct.new(:op, :operand)
    Binary = Struct.new(:op, :lhs, :rhs)
    Cond = Struct.new(:cond, :then_e, :otherwise)
    Lambda = Struct.new(:param, :body)
    Let = Struct.new(:name, :value, :body)
    Index = Struct.new(:base, :index)
    Range = Struct.new(:base, :low, :high)
    Call = Struct.new(:name, :args)

    Clause = Struct.new(:kind, :expr, :label, :source, :line, :result_name, :origin, :qualifier) do
      def initialize(kind, expr, label = nil, source = "", line = 0, result_name = nil, origin = "spec-file", qualifier = "")
        super
      end
    end

    FunctionSpec = Struct.new(:name, :params, :return_type, :clauses, :unroll, :line) do
      def initialize(name, params, return_type, clauses = [], unroll = nil, line = 0)
        super
      end

      def of_kind(kind)
        clauses.select { |c| c.kind == kind }
      end

      def invariants_for(loop_index)
        for_loop("invariant", loop_index)
      end

      def decreases_for(loop_index)
        for_loop("decreases", loop_index)
      end

      def for_loop(kind, loop_index)
        clauses.select { |c| c.kind == kind && (c.label.nil? || c.label == loop_index.to_s) }
      end

      def param_names
        params.map { |_, n| n }
      end
    end

    class SpecError < StandardError; end

    TOKEN_RE = %r{
      (?<ws>\s+)
      | (?<comment>--[^\n]*|//[^\n]*|/\*.*?\*/)
      | (?<real>\d+\.\d+(?:[eE][-+]?\d+)?)
      | (?<number>0[xX][0-9a-fA-F]+|\d+)
      | (?<ident>[A-Za-z_][A-Za-z_0-9']*)
      | (?<op>
          <<|>>|<=|>=|==|!=|&&|\|\||->|\.\.|
          [≤≥≡≢∧∨¬→×λ]|
          [-+*/%<>!?:;,(){}=\[\].\\]
        )
    }xm

    NORMALIZE = {
      "==" => "≡",
      "!=" => "≢",
      "<=" => "≤",
      ">=" => "≥",
      "&&" => "×",
      "∧" => "×",
      "||" => "∨",
      "!" => "¬",
      "->" => "→",
      "\\" => "λ"
    }.freeze

    Token = Struct.new(:kind, :text, :line)

    def self.tokenize(text)
      tokens = []
      pos = 0
      line = 1
      len = text.length
      while pos < len
        m = TOKEN_RE.match(text, pos)
        raise SpecError, "line #{line}: unexpected character #{text[pos].inspect}" if m.nil? || m.begin(0) != pos

        value = m[0]
        kind = m.names.find { |n| !m[n].nil? }
        if kind == "ws" || kind == "comment"
          line += value.count("\n")
        else
          value = NORMALIZE.fetch(value, value) if kind == "op"
          tokens << Token.new(kind, value, line)
        end
        pos = m.end(0)
      end
      tokens << Token.new("eof", "", line)
      tokens
    end

    BINARY_LEVELS = [
      ["→"],
      ["∨"],
      ["×"],
      ["≡", "≢", "≤", "<", "≥", ">"],
      ["<<", ">>"],
      ["+", "-"],
      ["*", "/", "%"]
    ].freeze

    CLAUSE_KINDS = %w[
      requires ensures invariant assume acquires releases allocates frees owns
      decreases modifies sets clears returns counts derives invalidates throws
    ].freeze

    CONTRACT_KINDS = {
      "pre" => "requires",
      "requires" => "requires",
      "post" => "ensures",
      "ensures" => "ensures",
      "invariant" => "invariant",
      "assume" => "assume",
      "acquires" => "acquires",
      "releases" => "releases",
      "allocates" => "allocates",
      "frees" => "frees",
      "owns" => "owns",
      "decreases" => "decreases",
      "modifies" => "modifies",
      "sets" => "sets",
      "clears" => "clears",
      "returns" => "returns",
      "counts" => "counts",
      "derives" => "derives",
      "invalidates" => "invalidates",
      "throws" => "throws"
    }.freeze

    class Parser
      def initialize(tokens)
        @tokens = tokens
        @pos = 0
      end

      def current
        @tokens[@pos]
      end

      def at?(text)
        current.text == text
      end

      def accept?(text)
        if at?(text)
          @pos += 1
          return true
        end
        false
      end

      def expect(text)
        raise SpecError, "line #{current.line}: expected #{text.inspect}, got #{current.text.inspect}" unless at?(text)

        tok = current
        @pos += 1
        tok
      end

      def parse_file
        specs = []
        specs << parse_function while current.kind != "eof"
        specs
      end

      def parse_function
        line = current.line
        raise SpecError, "line #{line}: expected `fn`" unless accept?("fn") || accept?("function")

        name_tok = current
        raise SpecError, "line #{line}: expected function name" unless name_tok.kind == "ident"

        @pos += 1
        name = name_tok.text

        params = []
        while at?("(")
          expect("(")
          until at?(")")
            pname_tok = current
            raise SpecError, "line #{pname_tok.line}: expected parameter name" unless pname_tok.kind == "ident"

            @pos += 1
            expect(":")
            words = []
            until at?(")") || at?(",")
              words << current.text
              @pos += 1
            end
            raise SpecError, "line #{current.line}: expected parameter type" if words.empty?

            params << [words.join(" "), pname_tok.text]
            break unless accept?(",")
          end
          expect(")")
        end

        return_type = nil
        if accept?("→")
          words = []
          while current.kind == "ident" || current.text == "*" || current.text == "&"
            words << current.text
            @pos += 1
          end
          return_type = words.join(" ")
        end

        spec = FunctionSpec.new(name, params, return_type, [], nil, line)

        expect("{")
        until at?("}")
          spec_line = current.line
          kind_tok = current
          raise SpecError, "line #{spec_line}: expected clause kind" unless kind_tok.kind == "ident"

          kind = kind_tok.text
          @pos += 1

          if kind == "unroll"
            num = current
            raise SpecError, "line #{spec_line}: expected unroll count" unless num.kind == "number"

            @pos += 1
            spec.unroll = Integer(num.text, 0)
            accept?(";")
            next
          end

          raise SpecError, "line #{spec_line}: unknown clause #{kind.inspect}" unless CLAUSE_KINDS.include?(kind)

          label = nil
          if (kind == "invariant" || kind == "decreases") && current.kind == "number"
            label = current.text
            @pos += 1
            accept?(":")
          end

          expect("{")
          start = @pos
          expr = parse_expr
          source = @tokens[start...@pos].map(&:text).join(" ")
          expect("}")
          accept?(";")
          spec.clauses << Clause.new(kind, expr, label, source, spec_line)
        end
        expect("}")
        spec
      end

      def parse_expr
        if at?("λ")
          @pos += 1
          names = []
          while current.kind == "ident"
            names << current.text
            @pos += 1
          end
          raise SpecError, "line #{current.line}: expected lambda parameter" if names.empty?

          expect(".")
          body = parse_expr
          names.reverse_each { |pn| body = Lambda.new(pn, body) }
          return body
        end

        if at?("let")
          @pos += 1
          name_tok = current
          raise SpecError, "line #{name_tok.line}: expected let variable name" unless name_tok.kind == "ident"

          @pos += 1
          @pos += 1 until at?("=") if accept?(":")
          expect("=")
          value = parse_expr
          raise SpecError, "line #{current.line}: expected `in`" unless accept?("in")

          return Let.new(name_tok.text, value, parse_expr)
        end

        if at?("if")
          @pos += 1
          cond = parse_expr
          raise SpecError, "line #{current.line}: expected `then`" unless accept?("then")

          then_e = parse_expr
          raise SpecError, "line #{current.line}: expected `else`" unless accept?("else")

          return Cond.new(cond, then_e, parse_expr)
        end

        parse_binary(0)
      end

      def parse_binary(level)
        return parse_unary if level >= BINARY_LEVELS.length

        ops = BINARY_LEVELS[level]
        if ops == ["→"]
          lhs = parse_binary(level + 1)
          if current.kind == "op" && at?("→")
            @pos += 1
            return Binary.new("→", lhs, parse_binary(level))
          end
          return lhs
        end

        node = parse_binary(level + 1)
        while current.kind == "op" && ops.include?(current.text)
          op = current.text
          @pos += 1
          node = Binary.new(op, node, parse_binary(level + 1))
        end
        node
      end

      def parse_unary
        tok = current
        if tok.kind == "op" && %w[- + ¬ *].include?(tok.text)
          @pos += 1
          return Unary.new(tok.text, parse_unary)
        end
        parse_application
      end

      def parse_application
        head = parse_atom
        args = []
        args << parse_atom while starts_atom?
        return head if args.empty?
        raise SpecError, "function application head must be an identifier" unless head.is_a?(Ref)

        Call.new(head.name, args)
      end

      def starts_atom?
        tok = current
        return true if tok.kind == "number" || tok.kind == "real"
        return !%w[in then else let if].include?(tok.text) if tok.kind == "ident"

        tok.kind == "op" && tok.text == "("
      end

      def parse_atom
        node = parse_atom_head
        while at?("[")
          expect("[")
          low = parse_expr
          if accept?("..")
            high = parse_expr
            expect("]")
            node = Range.new(node, low, high)
          else
            expect("]")
            node = Index.new(node, low)
          end
        end
        node
      end

      def parse_atom_head
        tok = current
        if tok.kind == "number"
          @pos += 1
          return Num.new(Integer(tok.text, 0))
        elsif tok.kind == "real"
          @pos += 1
          return Real.new(tok.text.to_f)
        elsif tok.kind == "ident"
          @pos += 1
          return Ref.new(tok.text)
        elsif accept?("(")
          inner = parse_expr
          expect(")")
          return inner
        end
        raise SpecError, "line #{tok.line}: expected expression, got #{tok.text.inspect}"
      end
    end

    def self.parse_spec_file(text)
      Parser.new(tokenize(text)).parse_file
    end

    def self.parse_contract_annotations(annotations, name, params)
      clauses = []
      annotations.each do |text|
        head, rest = text.split(":", 2)
        next unless head && rest

        kind = CONTRACT_KINDS[head.strip]
        next unless kind

        body = rest.strip
        label = nil
        result_name = nil
        if kind == "ensures"
          m = /\A\s*([A-Za-z_]\w*)\s*:\s*(.+)\z/m.match(body)
          if m && !/\A\s*[A-Za-z_]\w*\s*:\s*:/.match?(body)
            result_name = m[1]
            body = m[2]
          end
        elsif kind == "invariant"
          m = /\A\s*(\d+)\s*:\s*(.+)\z/m.match(body)
          if m
            label = m[1]
            body = m[2]
          end
        end

        expr = Parser.new(tokenize(body)).parse_expr
        clauses << Clause.new(kind, expr, label, body.strip, 0, result_name, "source")
      end
      return nil if clauses.empty?

      FunctionSpec.new(name, params, nil, clauses)
    end

    def self.merge_specs(primary, extra)
      return extra if primary.nil?
      return primary if extra.nil?

      FunctionSpec.new(
        primary.name,
        primary.params.empty? ? extra.params : primary.params,
        primary.return_type || extra.return_type,
        extra.clauses + primary.clauses,
        primary.unroll.nil? ? extra.unroll : primary.unroll,
        primary.line
      )
    end
  end
end
