# A File's seek, tell and pos= in a program that defines no method of those names and has no prelude (the host send of
# the lowering): from the start, the position and the end, by number and by name; any other receiver has no such method.
File.binwrite("seekable", (0...64).map { |i| (65 + (i % 26)).chr }.join)
f = File.open("seekable", "rb")
out = [f.read(4), f.tell]
out << f.seek(10) << f.read(3) << f.tell
out << f.seek(2, 1) << f.read(2)
out << f.seek(-4, 2) << f.read(10) << f.read(1)
out << f.seek(5, :SET) << f.read(1)
f.pos = 30
out << f.read(2) << f.tell
begin
  f.seek(-1)
rescue SystemCallError => e
  out << e.class
end
out << f.seek(1000) << f.read(1)
f.close
[3, "s", []].each do |o|
  begin
    o.seek(1)
  rescue NoMethodError => e
    out << e.class
  end
end
begin
  :s.tell
rescue NoMethodError => e
  out << e.class
end
p out
