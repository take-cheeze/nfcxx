# Pathname core path operations and equality
a = Pathname.new("/usr/local/bin/ruby")
b = Pathname("/usr/local/bin/ruby")
c = Pathname.new("foo/bar/../baz.rb")

r = [
  a == b,
  a.eql?(b),
  a.to_s,
  a.to_path,
  a.inspect,
  a.dirname.to_s,
  a.parent.to_s,
  a.basename.to_s,
  c.basename(".rb").to_s,
  c.extname,
  c.cleanpath.to_s,
  a.absolute?,
  c.relative?,
  Pathname.new("/").root?,
  Pathname.new("/a/b").join("c", "d.txt").to_s,
  (Pathname.new("/a/b") + "c").to_s,
  Pathname.new("/a/b/c").relative_path_from(Pathname.new("/a/d")).to_s,
  File.join(Pathname.new("/x"), "y"),
  File.basename(Pathname.new("/x/y.rb")),
]
r
