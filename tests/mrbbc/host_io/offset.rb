# File.write(path, data, offset) and binwrite: the file is made when missing and is not truncated; nil as offset truncates
p File.binwrite("part", "abcdef", 0)
p File.binwrite("part", "XY", 2)
p File.write("part", 77, 5)
p File.binread("part")
p File.binwrite("hole", "\xff".b, 3), File.binread("hole")
p File.write("part", "new", nil), File.read("part")
p IO.binwrite("part", "z", 1), File.read("part")
begin
  File.binwrite("part", "a", -1)
rescue SystemCallError => e
  p e.class
end
begin
  File.binwrite("none/part", "a", 1)
rescue SystemCallError => e
  p e.class
end
p File.read("part")
# two processes write their parts of one file
pid = fork do
  File.binwrite("both", "child", 4)
  exit!(0)
end
File.binwrite("both", "main", 0)
Process.wait(pid)
p $?.success?, File.read("both")
