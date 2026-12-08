# frozen_string_literal: true

require 'stringio'
require_relative 'shard_output'

# PROC_SPEC_CHUNK: each compiled block's spec row (PROC_SPEC_ROWS, codegen_block_fallback.rb) was registered by a static
# initializer of its own, a call per block. A text pass over each finished translation unit (after the shard split)
# moves its rows into one constant table instead, which a single static initializer links into the runtime's list
# (bc2cpp.rb's Bc2cppProcSpecChunk). That initializer stores the table's address only, so neither the table nor a row
# is read before the first Proc#arity or Proc#parameters.
#
# A registration moves only from where the table can stand for it: the same preprocessor arm as the end of the unit's
# methods (for a sharded main file, inside its closing `#ifndef BC2CPP_SHARD_PRELUDE_ONLY`), at brace depth 0. Any
# other is left as it was. BC2CPP_PROC_SPEC_CHUNK=0 leaves every one.
module ProcSpecChunk
  ENV_KEY = 'BC2CPP_PROC_SPEC_CHUNK'
  REGISTRATION = /\Astatic const int (bc2cpp_proc_spec_\d+) = bc2cpp_proc_spec_register\(&(\1_row\d+)\);\n?\z/
  PRELUDE_END = "#endif // #{ShardOutput::PRELUDE_ONLY}"

  module_function

  def enabled?(env = ENV)
    env[ENV_KEY] != '0'
  end

  # Registered before ShardOutput and IMPLICIT_STATE: at_exit runs last-in first-out, so this reads the files they leave.
  def capture_stdout(out_dir, symbol, shards)
    original = $stdout
    buffer = StringIO.new
    $stdout = buffer
    at_exit do
      $stdout = original
      next if $!

      paths = (1...shards).map { |k| ShardOutput.shard_path(out_dir, symbol, k) }.select { |p| File.file?(p) }
      paths.each { |path| File.write(path, rewrite(File.read(path))) }
      original.write(rewrite(buffer.string))
    end
  end

  # One translation unit's text with its movable registrations replaced by the table and its one registration.
  def rewrite(text)
    lines = text.lines
    return text if lines.none? { |l| l.start_with?('static const int bc2cpp_proc_spec_') }

    scan = ShardOutput.scan_lines(lines)
    arms = conditional_arms(scan)
    last = lines.rindex { |l| !l.strip.empty? }
    at = last && lines[last].rstrip == PRELUDE_END ? last : lines.size
    arm = arms[at]
    rows = []
    kept = lines.each_with_index.map do |line, i|
      m = !scan[i][:pp] && scan[i][:depth].zero? && arms[i] == arm && REGISTRATION.match(line)
      next line unless m

      rows << m[2]
      nil
    end
    return text if rows.empty?

    kept.insert(at, table(rows)).compact.join
  end

  # Per line (and one past the last), the conditional arms it is in, outermost first: [opening line, arm number] each.
  def conditional_arms(scan)
    stack = []
    out = scan.each_with_index.map do |info, i|
      here = stack.dup
      case info[:directive]
      when 'if', 'ifdef', 'ifndef' then stack.push([i, 0])
      when 'elif', 'else' then stack[-1] = [stack[-1][0], stack[-1][1] + 1] unless stack.empty?
      when 'endif' then stack.pop
      end
      here
    end
    out << stack.dup
  end

  def table(rows)
    "// PROC_SPEC_CHUNK (proc_spec_chunk.rb): this unit's block spec rows, linked in by one registration.\n" \
      "static const Bc2cppProcSpec* const bc2cpp_proc_spec_rows[] = { #{rows.map { |r| "&#{r}" }.join(', ')} };\n" \
      "static Bc2cppProcSpecChunk bc2cpp_proc_spec_chunk = { bc2cpp_proc_spec_rows, #{rows.size}, nullptr };\n" \
      "static const int bc2cpp_proc_spec_chunked = bc2cpp_proc_spec_register(&bc2cpp_proc_spec_chunk);\n"
  end
end
