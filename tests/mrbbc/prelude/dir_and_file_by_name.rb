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
path = "#{dir}/b"
File.open(path) { |f| p f.gets, f.eof?, f.gets, f.gets, f.eof? }
File.open(path) { |f| p f.readlines }
File.open(path) { |f| f.each_line { |l| p l } }
File.open(path) { |f| p f.readline, f.read }
f = File.open(path); p f.gets, f.read(3), f.pos; f.close
File.open(path) { |f| p f.gets(chomp: true), f.readlines(chomp: true) }
File.open(path) { |f| m = :gets; p f.send(m), f.send(:eof?) }
File.delete("#{dir}/a", "#{dir}/b")
Dir.rmdir(dir)
p [5, 6].index.with_index { |_, i| i == 1 }, [5, 6].index.with_index { |x, i| x == 5 && i == 1 }, [5, 6].index(6)
p [5, 6].find_index.with_index { |_, i| i == 1 }, [5, 6].index.class

# a File of a mode with an encoding, after one that was read whole
path = "/tmp/mrbbc-lines-#{Process.pid}"
File.write(path, "abcdefg\nhij\n")
p(File.open(path) { |f| [f.read(3), f.send(:read, 2), f.read, f.read(1)] })
p(File.open(path, "r:bom|utf-8") { |f| [f.send(:read, 3), f.public_send(:read), f.send(:read, 4), f.send(:eof?)] })
p(File.open(path, "r:utf-8") { |f| [f.send(:readline), f.send(:pos), f.send(:getc)] })
File.write(path, "\u{feff}a: \u00e9\n")
p(File.open(path, "r:bom|UTF-8") { |f| [f.read.bytes, f.eof?] }, File.open(path, "r:bom|utf-8") { |f| f.send(:gets).bytes })
File.open(path, "r:utf-8:utf-8") { |f| p f.send(:read, 4).bytes, f.send(:read).bytes }
File.delete(path)
