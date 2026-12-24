# Dir.each_child and foreach, a File's read by a name made at run time, and index without a block
dir = "/tmp/mrbbc-dir-#{Process.pid}"
Dir.mkdir(dir)
File.write("#{dir}/a", "1")
File.write("#{dir}/b", "hello\nworld\n")
seen = []
p Dir.each_child(dir) { |f| seen << f }
p seen.sort, Dir.each_child(dir).to_a.sort
seen = []
Dir.foreach(dir) { |f| seen << f }
p seen.sort
File.open("#{dir}/b", "r:bom|utf-8") do |f|
  name = :read
  p f.send(:read, 3), f.public_send(name, 4), f.__send__(name), f.send(name, 5)
end
File.delete("#{dir}/a", "#{dir}/b")
Dir.rmdir(dir)
p [5, 6].index.with_index { |_, i| i == 1 }, [5, 6].index.with_index { |x, i| x == 5 && i == 1 }, [5, 6].index(6)
p [5, 6].find_index.with_index { |_, i| i == 1 }, [5, 6].index.class
