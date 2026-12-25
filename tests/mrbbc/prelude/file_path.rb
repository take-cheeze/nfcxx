# frozen_string_literal: true

# File.path, also beside a program's methods of the name
class Entry
  attr_reader :path
  def initialize(path) = @path = path
  def to_path = @path
end

p File.path("/a/b"), File.path(Entry.new("/z")), Entry.new("q").path
p [["a", Entry.new("b/c")]].flatten.map { |path| File.path(path) }
[nil, 3].each do |bad|
  File.path(bad)
rescue TypeError => e
  p e.message
end
begin
  File.path("a\0b")
rescue ArgumentError => e
  p e.message
end
