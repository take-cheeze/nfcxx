# a Pathname where a file name is expected
require "pathname"
root = Pathname.new("/tmp")
File.write("/tmp/mrbbc_pathname_args.txt", "hey")
p File.read(root.join("mrbbc_pathname_args.txt"))
p File.exist?(root.join("mrbbc_pathname_args.txt")), File.binread(root.join("mrbbc_pathname_args.txt"))
s = +""; s << File.read(root.join("mrbbc_pathname_args.txt")); p s
class Dig; def read(x) = x; def update(x) = p(x); end
Dig.new.update(File.read(root.join("mrbbc_pathname_args.txt")))
File.delete(root.join("mrbbc_pathname_args.txt"))
