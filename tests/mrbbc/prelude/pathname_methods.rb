# frozen_string_literal: true

# with: closed_world_pathname.rb
# Pathname, which CRuby 4.0 has built in, with the methods the runtime's own class lacks
paths = %w[a a/b /a/b / . .. ./a ../a a/ a//b a/./b a/../b ../../a /../a a/b/. a.rb /x/y.tar.gz .bashrc a/b/../../..]
paths.each do |a|
  path = Pathname.new(a)
  p [path, path.cleanpath, path.cleanpath(true), path.parent, path.dirname, path.basename, path.extname, path.split, path.root?, path.absolute?]
  up = []
  path.ascend { |x| up << x.to_s }
  down = []
  path.descend { |x| down << x.to_s }
  p up, down, path.each_filename.to_a, path.sub_ext(".x"), path.sub("a", "q"), path.sub(/b/) { |m| m.upcase }
  p paths.map { |b| (path + b).to_s }, paths.map { |b| path.join("k", b, "../z").to_s }
  p(paths.map do |b|
    path.relative_path_from(Pathname.new(b)).to_s
  rescue ArgumentError => e
    e.message
  end)
end
class Pathname
  def shout = to_s.upcase
end
class Sub < Pathname; end
p Pathname("a/b").shout, Sub.new("x") + "y", Sub.new("x").parent.class, Pathname(Pathname("q")).to_path
p Pathname("a") == Pathname("a"), Pathname("a").eql?(Pathname("b")), { Pathname("a") => 1 }[Pathname("a")], (Pathname("a") <=> Pathname("b"))
p Pathname("a") / "b", "#{Pathname("a/b")}/c", File.join(Pathname("a"), "b"), File.join(Sub.new("a"), "b"), [Pathname("b"), Pathname("a")].sort
[nil, 1, "a\0b"].each do |bad|
  Pathname.new(bad)
rescue TypeError, ArgumentError => e
  p e.class, e.message
end
here = Pathname.new(File.realpath("."))
p here.directory?, here.exist?, (here + "no such file").exist?, here.realpath == here, here.children.size == Dir.children(here.to_s).size
Holder = Struct.new(:to_path)
p Pathname.new(Holder.new("held/x")), Pathname("a") + Holder.new("y")
