# frozen_string_literal: true

# File.foreach with a literal block, a block value, chomp: and without a block
path = "/tmp/mrbbc_file_foreach.#{Process.pid}"
File.write(path, "one\ntwo\n\nfour")
File.foreach(path) { |line| p line }
p File.foreach(path) { |line| line }
def lines(path, &block) = File.foreach(path, &block)
got = []
lines(path) { |line| got << line }
p got
File.foreach(path, chomp: true) { |line| p line }
p File.foreach(path).to_a, File.foreach(path, chomp: true).first(2)
begin
  File.foreach("/nonexistent/file") { |line| p line }
rescue Errno::ENOENT => e
  p e.class
end
File.delete(path)
