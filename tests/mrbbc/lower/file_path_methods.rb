# File's path methods that need no host (mrbbc_host_const_send): dirname (with a level), basename with a suffix (".*" too),
# join (separators merged, nested Arrays flattened), split, absolute_path? and expand_path / absolute_path of an absolute
# path or directory; ::File is File. CRuby 4.0's values (the pinned mruby has no File).
r = []
r << [File.dirname("/"), File.dirname("a/"), File.dirname("//a"), File.dirname("a//b//"), File.dirname("/a"),
      File.dirname(""), File.dirname("a"), File.dirname("/a/b/c", 2), File.dirname("/a/b/c", 0), File.dirname("a/b", 5),
      File.dirname("///"), ::File.dirname("x/y/z.rb")]
r << [File.basename("/", ".rb"), File.basename("a/b.rb", ".rb"), File.basename("a/b.rb", ".*"), File.basename(".rb", ".rb"),
      File.basename("b.rb/", ".rb"), File.basename("a.tar.gz", ".gz"), File.basename("a.tar.gz", "*"), File.basename("x", ""),
      File.basename("", ".rb"), File.basename(".bashrc", ".*"), File.basename("a.", ".*"), File.basename("//", "")]
parts = ["lib", "mrbbc"]
r << [File.join, File.join("a"), File.join("a/", "/b"), File.join("a//", "b"), File.join("a", "//b"), File.join("", "b"),
      File.join("a", ""), File.join("a", ["b", ["c"]]), File.join("/", "x"), File.join("", ""), File.join([]),
      File.join(*parts), File.join("root", *parts, "x.rb")]
r << [File.expand_path("/a/../b/./c/"), File.expand_path("x", "/y"), File.expand_path("../x", "/y/z"), File.expand_path("//a"),
      File.expand_path("/.."), File.expand_path("a//b", "/"), File.expand_path("/a/b/.."), File.expand_path("", "/q"),
      File.expand_path("..", "/"), File.expand_path("../vendor/gems", "/srv/app/lib")]
r << [File.absolute_path("~", "/r"), File.absolute_path("x/..", "/r"), File.absolute_path?("/x"), File.absolute_path?("x"),
      File.split("/a/b"), File.split("a"), File.split("/"), File::SEPARATOR, File::ALT_SEPARATOR, File::PATH_SEPARATOR]
r
