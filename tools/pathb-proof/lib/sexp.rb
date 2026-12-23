# S-expression parser for Path B IR.
module PathbProof
  Sym = Struct.new(:sigil, :name) do
    def to_s
      "#{sigil}\"#{name}\""
    end
  end

  Str = Struct.new(:value) do
    def to_s
      "\"#{value}\""
    end
  end

  class Atom < String
  end

  module Sexp
    def self.read_string(text, pos)
      pos += 1
      q = text.index('"', pos)
      if q
        slice = text.byteslice(pos, q - pos)
        return [slice, q + 1] unless slice.include?('\\')
      end
      out = +""
      n = text.bytesize
      while pos < n
        ch = text.getbyte(pos)
        if ch == 34 # '"'
          return [out, pos + 1]
        elsif ch == 92 # '\\'
          pos += 1
          raise ArgumentError, "unterminated escape in IR string" if pos >= n

          esc = text.getbyte(pos)
          if esc == 110 # 'n'
            out << "\n"
            pos += 1
          elsif esc == 116 # 't'
            out << "\t"
            pos += 1
          elsif esc == 114 # 'r'
            out << "\r"
            pos += 1
          elsif esc == 34 || esc == 92
            out << esc.chr
            pos += 1
          elsif esc >= 48 && esc <= 55 && pos + 2 < n &&
                text.getbyte(pos + 1).between?(48, 55) &&
                text.getbyte(pos + 2).between?(48, 55)
            out << text.byteslice(pos, 3).to_i(8).chr
            pos += 3
          else
            out << esc.chr
            pos += 1
          end
        else
          out << ch.chr
          pos += 1
        end
      end
      raise ArgumentError, "unterminated string in IR"
    end

    def self.parse_sexps(text)
      stack = [[]]
      i = 0
      n = text.bytesize
      while i < n
        ch = text.getbyte(i)
        if ch == 32 || ch == 9 || ch == 10 || ch == 13 || ch == 11 || ch == 12
          i += 1
        elsif ch == 59 # ';'
          nl = text.index("\n", i)
          i = nl ? nl + 1 : n
        elsif ch == 40 # '('
          lst = []
          stack[-1] << lst
          stack << lst
          i += 1
        elsif ch == 41 # ')'
          raise ArgumentError, "unexpected ')' in IR" if stack.length == 1

          stack.pop
          i += 1
        elsif ch == 34 # '"'
          s, i = read_string(text, i)
          stack[-1] << Str.new(s)
        elsif (ch == 36 || ch == 64 || ch == 38) && i + 1 < n && text.getbyte(i + 1) == 34
          s, i = read_string(text, i + 1)
          stack[-1] << Sym.new(ch.chr, s)
        else
          j = i
          while j < n
            d = text.getbyte(j)
            break if d == 32 || d == 9 || d == 10 || d == 13 || d == 11 || d == 12 || d == 40 || d == 41 || d == 34

            j += 1
          end
          stack[-1] << Atom.new(text.byteslice(i, j - i))
          i = j
        end
      end
      raise ArgumentError, "unclosed '(' in IR" unless stack.length == 1

      stack[0]
    end
  end
end
