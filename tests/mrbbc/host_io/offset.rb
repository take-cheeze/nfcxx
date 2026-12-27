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
# readpartial takes no more of a pipe than it was asked for: another process reads on from there
queue, numbers = IO.pipe
numbers.write([10, 20, 30, 40].pack("V*"))
numbers.close
p queue.readpartial(4).unpack("V")
pid = fork do
  puts "child #{queue.readpartial(4).unpack("V")} #{queue.readpartial(4).unpack("V")}"
end
Process.wait(pid)
p queue.readpartial(4).unpack("V")
begin
  queue.readpartial(4)
rescue EOFError => e
  puts e.message
end
