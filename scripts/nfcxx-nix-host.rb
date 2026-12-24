# The two pipes between build/nfcnix and scripts/nfcxx-nix-helper.rb (docs/notes/nix.md, "Ruby parts"; HelperProcess in
# tools/nix/helper.cpp is the other end). One JSON object a line, and either side may ask while it is being asked:
#   {"call":NAME, ...}   nfcnix wants something done here; the reply is {"return":VALUE}, {"error":TEXT,"trace":[...]}, or
#                        {"failed":true,"trace":[...]} when it was a request to nfcnix that failed: nfcnix has kept that error
#   {"op":NAME, ...}     a request to nfcnix; the reply is {"answer":VALUE} or {"failed":true}
require "json"

# an error to show to the user
class NixError < StandardError
  # what was being done, innermost first
  def trace = (@trace ||= [])
end

# a request to nfcnix failed; it knows why
class HostFailure < NixError; end

# nfcnix has ended
class HostGone < StandardError; end

class NixHost
  attr_reader :info

  def initialize(input, output)
    @input = input
    @output = output
    @info = read
  end

  # Serves calls until nfcnix closes the pipe. The block does one: its result is the reply.
  def serve(&block)
    @block = block
    while (message = receive)
      reply(message)
    end
  end

  # asks nfcnix for OP, and does what it wants to know first
  def ask(op, args = {})
    request = { "op" => op }
    args.each { |key, value| request[key] = value }
    write(request)
    loop do
      message = read
      if message.key?("call") then reply(message)
      elsif message["failed"] then raise HostFailure, op
      else return message["answer"]
      end
    end
  end

  private

  def receive
    line = @input.gets
    line && JSON.parse(line)
  end

  def read
    receive || raise(HostGone, "nfcnix has ended")
  end

  def write(message)
    line = JSON.generate(message) + "\n"
    $stdout.flush   # nfcnix may write next
    @output.write(line)
    @output.flush
  end

  def reply(message)
    write(answer(message))
  end

  def answer(message)
    { "return" => @block.call(message) }
  rescue HostFailure => e
    { "failed" => true, "trace" => e.trace }
  rescue NixError => e
    { "error" => e.message, "trace" => e.trace }
  rescue JSON::JSONError, SystemCallError => e
    { "error" => e.message, "trace" => [] }
  end
end

# what several parts use
module NixUtil
  module_function

  def log(text)
    $stderr.write(text + "\n")
  end

  def warning(text)
    log("warning: " + text)
  end

  def shell_quote(text) = "'" + text.gsub("'") { "'\\''" } + "'"

  # keys in order, as Nix writes them
  def sorted(value)
    case value
    when Hash
      result = {}
      value.keys.sort.each { |key| result[key] = sorted(value[key]) }
      result
    when Array then value.map { |item| sorted(item) }
    else value
    end
  end

  # JSON text as Nix writes it: keys in order, two spaces for each level
  def pretty(value, indent = "")
    case value
    when Hash
      return "{}" if value.empty?
      items = value.keys.sort.map { |key| "\n#{indent}  #{JSON.generate(key)}: #{pretty(value[key], indent + "  ")}" }
      "{#{items.join(",")}\n#{indent}}"
    when Array
      return "[]" if value.empty?
      items = value.map { |item| "\n#{indent}  #{pretty(item, indent + "  ")}" }
      "[#{items.join(",")}\n#{indent}]"
    else JSON.generate(value)
    end
  end

  # without "." and "..", and without a slash at the end
  def canon_path(path)
    parts = []
    path.split("/").each do |part|
      if part == ".." then parts.pop
      elsif !part.empty? && part != "." then parts << part
      end
    end
    "/" + parts.join("/")
  end

  # FILE is whole at any time for the processes that read it, and keeps its mode; what a link points to is written in place
  def write_whole(file, text)
    return File.write(file, text) if File.symlink?(file)
    tmp = "#{File.dirname(file)}/.#{File.basename(file)}.#{Process.pid}"
    File.write(tmp, text)
    File.chmod(File.stat(file).mode & 0o777, tmp) if File.file?(file)
    File.rename(tmp, file)
  end

  # as lstat sees it
  def exists?(path) = File.symlink?(path) || File.exist?(path)

  def percent_decode(text)
    return text unless text.include?("%")
    text.gsub(/(?:%[0-9A-Fa-f]{2})+/) { |run| [run.delete("%")].pack("H*").force_encoding("UTF-8") }
  end

  # KEEP: characters that stay besides letters, digits and -._~
  def percent_encode(text, keep = "")
    text.gsub(/[^A-Za-z0-9._~-]/) { |char| keep.include?(char) ? char : char.bytes.map { |byte| format("%%%02X", byte) }.join }
  end
end
