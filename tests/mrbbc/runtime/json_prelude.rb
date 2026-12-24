# JSON for a compiled program that requires it (ScriptWorldMrbbcBuild compiles this file before the program's; the parser and
# the string quoting are nfcpoly's: __mrbbc_json, mrbrt_json.cpp). The values, the text of generate and pretty_generate and
# the error classes are those of CRuby's json; the messages of ParserError are nfcpoly's. An option not handled here raises
# NotImplementedError.
module JSON
  class JSONError < StandardError; end
  class ParserError < JSONError; end
  class NestingError < ParserError; end
  class GeneratorError < JSONError; end

  # What a generator call was asked for, and how deep it is: to_json(state) of a program's class goes on with it.
  class State
    def initialize(indent, space, object_nl, array_nl, max_nesting, allow_nan)
      @indent = indent
      @space = space
      @object_nl = object_nl
      @array_nl = array_nl
      @max_nesting = max_nesting
      @allow_nan = allow_nan
      @depth = 0
    end

    def generate(value)
      out = +""
      write(out, value)
      out
    end

    def write(out, value)
      case value
      when nil then out << "null"
      when true then out << "true"
      when false then out << "false"
      when String then out << quote(value)
      when Integer then out << value.to_s
      when Float then out << float(value)
      when Symbol then out << quote(value.to_s)
      when Hash then write_hash(out, value)
      when Array then write_array(out, value)
      else out << value.to_json(self)
      end
      nil
    end

    def quote(string)
      text = __mrbbc_json(1, string)
      raise GeneratorError, "source sequence is illegal/malformed utf-8" if text.nil?
      text
    end

    private

    def float(value)
      raise GeneratorError, "#{value} not allowed in JSON" unless @allow_nan || value.finite?
      value.to_s
    end

    def enter
      @depth += 1
      return if @max_nesting == 0 || @depth <= @max_nesting
      raise NestingError, "nesting of #{@depth} is too deep"
    end

    def write_hash(out, hash)
      enter
      if hash.empty?
        out << "{}"
      else
        out << "{" << @object_nl
        first = true
        hash.each do |key, value|
          out << "," << @object_nl unless first
          first = false
          out << @indent * @depth << quote(key.to_s) << ":" << @space
          write(out, value)
        end
        out << @object_nl << @indent * (@depth - 1) << "}"
      end
      @depth -= 1
    end

    def write_array(out, array)
      enter
      if array.empty?
        out << "[]"
      else
        out << "[" << @array_nl
        first = true
        array.each do |value|
          out << "," << @array_nl unless first
          first = false
          out << @indent * @depth
          write(out, value)
        end
        out << @array_nl << @indent * (@depth - 1) << "]"
      end
      @depth -= 1
    end
  end

  def self.__state(options, pretty)
    indent = pretty ? "  " : ""
    space = pretty ? " " : ""
    object_nl = pretty ? "\n" : ""
    array_nl = pretty ? "\n" : ""
    max_nesting = 100
    allow_nan = false
    (options || {}).each do |key, value|
      case key.to_s
      when "indent" then indent = value
      when "space" then space = value
      when "object_nl" then object_nl = value
      when "array_nl" then array_nl = value
      when "max_nesting" then max_nesting = value || 0
      when "allow_nan" then allow_nan = value
      else raise NotImplementedError, "the JSON option #{key} is not lowered yet"
      end
    end
    State.new(indent, space, object_nl, array_nl, max_nesting, allow_nan)
  end

  def self.parse(source, options = nil)
    symbolize = false
    max_nesting = 100
    (options || {}).each do |key, value|
      case key.to_s
      when "symbolize_names" then symbolize = value
      when "max_nesting" then max_nesting = value || 0
      when "create_additions" then raise NotImplementedError, "the JSON option create_additions is not lowered yet" if value
      else raise NotImplementedError, "the JSON option #{key} is not lowered yet"
      end
    end
    raise TypeError, "no implicit conversion of #{source.nil? ? "nil" : source.class} into String" unless source.is_a?(String)
    result = __mrbbc_json(0, source, symbolize ? true : false, max_nesting)
    raise ParserError, result if result.is_a?(String)
    raise NestingError, "nesting of #{result} is too deep" if result.is_a?(Integer)
    result[0]
  end

  def self.generate(value, options = nil) = __state(options, false).generate(value)
  def self.pretty_generate(value, options = nil) = __state(options, true).generate(value)
  def self.load_file(path, options = nil) = parse(File.read(path), options)

  def self.dump(value, io = nil)
    text = State.new("", "", "", "", 0, true).generate(value)
    return text if io.nil?
    io.write(text)
    io
  end
end

class Object
  # a core value as itself, any other object as its to_s (a class with a to_json of its own has that one)
  def to_json(state = nil, *)
    state = JSON.__state(state, false) unless state.is_a?(JSON::State)
    case self
    when nil, true, false, String, Integer, Float, Symbol, Hash, Array then state.generate(self)
    else state.quote(to_s)
    end
  end
end
