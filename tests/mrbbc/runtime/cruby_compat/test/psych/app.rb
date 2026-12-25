# frozen_string_literal: true

# The program side of the psych test (psych 5.3.1's C extension, unmodified, built against the layer and the system's libyaml): the
# parser's events with their places, its errors, the emitter, and the C helpers of the visitors. run.sh runs it under CRuby with the
# extension built by mkmf, and lowered by mrbbc with the extension built against the layer; the outputs must be the same.

# (CRuby's -rpsych is psych.rb, which has the class)
unless Psych.const_defined?(:SyntaxError)
  class Psych::SyntaxError < ::RuntimeError
    attr_reader :offset, :problem, :context
    def initialize(file, line, col, offset, problem, context)
      super("(%s): %s at line %d column %d" % [file || "<unknown>", [problem, context].compact.join(" "), line, col])
      @offset = offset
      @problem = problem
      @context = context
    end
  end
end

unless Psych::Parser.const_defined?(:Mark)
  class Psych::Parser::Mark
    attr_reader :index, :line, :column
    def initialize(index, line, column)
      @index = index
      @line = line
      @column = column
    end
  end
end

class Events < Psych::Handler
  def event_location(*at) = @at = at
  %i[start_stream start_document end_document scalar alias start_sequence end_sequence start_mapping end_mapping end_stream].each do |name|
    define_method(name) { |*args| puts "#{name} #{args.inspect} #{@at.inspect}" }
  end
end

def parse(yaml, path = nil)
  parser = Psych::Parser.new
  parser.send(:_native_parse, Events.new, yaml, path)
  mark = parser.mark
  puts "mark #{[mark.index, mark.line, mark.column].inspect}"
rescue Psych::SyntaxError => e
  puts "#{e.class}: #{e.message} #{[e.offset, e.problem, e.context].inspect}"
end

puts Psych.libyaml_version.inspect
puts [Psych::Parser::ANY, Psych::Parser::UTF8, Psych::Parser::UTF16LE, Psych::Parser::UTF16BE].inspect
parse("a: 1\nb: [x, 'y', \"z\\n\"]\nc: &anchor\n  d: !ruby/object:Foo {}\ne: *anchor\n")
parse("%YAML 1.1\n%TAG ! tag:example.com,2026:\n--- !thing\n- |\n  text\n  more\n- >-\n  folded\n  line\n...\n")
parse("--- {a: [1, 2}\n", "bad.yml")
parse("a: b: c\n")
parse("")

class Out
  attr_reader :text
  def initialize = @text = +""
  def write(chunk)
    @text << chunk
    chunk.bytesize
  end
end

out = Out.new
emitter = Psych::Emitter.new(out)
emitter.canonical = false
emitter.indentation = 4
emitter.line_width = 0
puts [emitter.canonical, emitter.indentation, emitter.line_width].inspect
emitter.start_stream(Psych::Parser::UTF8)
emitter.start_document([], [], false)
emitter.start_mapping(nil, nil, true, 1)
emitter.scalar("name", nil, nil, true, false, 1)
emitter.scalar("two\nlines", nil, nil, true, false, 4)
emitter.scalar("list", nil, nil, true, false, 1)
emitter.start_sequence("l", nil, true, 1)
emitter.scalar("1", nil, nil, true, false, 1)
emitter.scalar("it's", nil, "!t", false, false, 3)
emitter.end_sequence
emitter.scalar("again", nil, nil, true, false, 1)
emitter.alias("l")
emitter.end_mapping
emitter.end_document(true)
emitter.end_stream
puts out.text
begin
  Psych::Emitter.new(Out.new).end_mapping
rescue RuntimeError => e
  puts "#{e.class}: #{e.message}"
end

class Psych::ClassLoader
  def at(path) = path2class(path)
end

%w[Psych::Parser Psych::Missing Missing::Parser Psych::Parser::ANY lower].each do |path|
  puts Psych::ClassLoader.new.at(path).inspect
rescue ArgumentError, TypeError => e
  puts "#{e.class}: #{e.message}"
end

class Psych::Visitors::ToRuby
  def made(*args) = build_exception(*args)
end

puts Psych::Visitors::ToRuby.allocate.made(ArgumentError, "a message").inspect
