# frozen_string_literal: true

# File's class methods in a program that has instance methods of the names, on a File the lowering cannot name
class Place
  def expand_path(x, y) = [:mine, x, y]
  def join(*parts) = [:mine, *parts]
  def dirname(a) = [:mine, a]
  def basename(a = nil) = [:mine, a]
  def extname(a) = [:mine, a]
  def getwd = :mine
end
module Tools
  class File
    def self.join(*parts) = [:tools, *parts]
    def self.expand_path(a, b) = [:tools, a, b]
  end

  def self.file = File
end
[File, Tools.file, Place.new].each do |f|
  p f.expand_path("../x", "/a/b"), f.join("a", "b"), f.join(*%w[q r])
end
[File, Place.new].each { |f| p f.dirname("/a/b"), f.basename("/a/b.c"), f.extname("/a/b.c") }
p [Dir, Place.new].map { |d| d.getwd.class }
begin
  Tools.file.extname("a.b")
rescue NoMethodError => e
  p e.class
end
require "uri"
p File.join("a", "b"), Tools.file.join("a", "b"), File.expand_path("../x", "/a/b")
