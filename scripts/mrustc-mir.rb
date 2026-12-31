# Reading mrustc's monomorphised MIR dump (docs/notes/mrustc-mir-format.md), for the translators that work from it.
require "set"

module MrustcLean
  # The words that start the statements and the terminators of a block. `CALLEE` only records a callee's signature and
  # path. A line of a program's function that starts with neither is collected in Dump#unknown.
  STATEMENTS = /\A(ASSIGN|SCOPEEND|TWOPHASE|SETFLAG|SAVEFLAG|LOADFLAG|DROP|ASM|ASM2|CALLEE)\b/
  TERMINATORS = /\A(GOTO|IF|CALL|SWITCH|SWITCHVALUE|RETURN|DIVERGE|PANIC|INCOMPLETE)\b/

  # "a, b, (c, d), " at depth 0 of (), [], {} and <>.
  def self.split_top(text)
    out = []
    depth = 0
    cur = +""
    text.each_char do |c|
      case c
      when "(", "[", "{", "<" then depth += 1
      when ")", "]", "}", ">" then depth -= 1
      end
      if c == "," && depth == 0
        out << cur.strip
        cur = +""
      else
        cur << c
      end
    end
    out << cur.strip unless cur.strip.empty?
    out
  end

  Fn = Struct.new(:sym, :path, :params, :ret, :locals, :blocks, :lean, keyword_init: true)
  Block = Struct.new(:id, :stmts, :term)

  # The dump: type records, the path of each symbol, and the functions of the program itself.
  class Dump
    attr_reader :types, :paths, :fns, :field_names, :copy, :unknown

    # `hir` is mrustc's dump of the crate's HIR, or nil: the names of the fields of its structs come from there.
    def initialize(text, hir = nil)
      @field_names = {}
      hir.to_s.scan(/^struct (\w+)\n\{\n((?:    .*\n)*?)\}/) do |name, body|
        @field_names[name] = body.lines.map { |l| l[/(\w+): /, 1] }
      end
      @unknown = []
      @types = {}
      @copy = Set.new
      @paths = {}
      @fns = []
      lines = text.lines.map(&:chomp)
      i = 0
      pending = nil
      while i < lines.size
        ln = lines[i]
        if (m = ln.match(/\Atype (\S+) \{\z/))
          fields = []
          enum = false
          i += 1
          until lines[i] == "}"
            body = lines[i].strip
            if (f = body.match(/\A(\d+) = (.+);\z/))
              fields << f[2]
            elsif body == "COPY;"
              @copy << m[1]
            elsif !body.match?(/\A(SIZE \d+, ALIGN \d+|COPY);\z/)
              enum = true
            end
            i += 1
          end
          @types[m[1]] = enum ? nil : fields
        elsif (m = ln.match(%r{\A/\* (.*) \*/\z}))
          pending = m[1]
        elsif (m = ln.match(/\Afn (\S+?)\((.*)\): (.+) \{\z/))
          path = pending
          @paths[m[1]] = path if path
          if path&.start_with?('::"bin#"::')
            fn = Fn.new(sym: m[1], path: path, params: MrustcLean.split_top(m[2]), ret: m[3], locals: {}, blocks: {})
            i = read_body(lines, i + 1, fn)
            @fns << fn
            next
          end
        end
        if (m = ln.match(%r{\A\s*CALLEE (\S+?)\(.*/\* (.*) \*/;\z}))
          @paths[m[1]] ||= m[2]
        end
        i += 1
      end
    end

    def read_body(lines, i, fn)
      cur = nil
      until lines[i] == "}"
        ln = lines[i].strip
        if (m = ln.match(/\Alet (var\d+): (.+);\z/))
          fn.locals[m[1]] = m[2]
        elsif (m = ln.match(/\A(\d+): \{\z/))
          cur = Block.new(m[1].to_i, [], nil)
          fn.blocks[cur.id] = cur
        elsif ln == "}"
          cur = nil
        elsif cur
          if (m = ln.match(%r{\ACALLEE (\S+?)\(.*/\* (.*) \*/;\z}))
            @paths[m[1]] ||= m[2]
          elsif TERMINATORS.match?(ln)
            cur.term = ln
          else
            @unknown << ln unless STATEMENTS.match?(ln)
            cur.stmts << ln
          end
        end
        i += 1
      end
      i + 1
    end
  end
end
