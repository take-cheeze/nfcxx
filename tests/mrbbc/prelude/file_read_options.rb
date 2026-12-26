# File.read and IO.read with a length, an offset, a mode and an encoding, in a program that has a read of its own
class Src
  def read(x, encoding: nil, **o) = [x, encoding]
end
path = "/tmp/mrbbc_file_read_options.txt"
File.write(path, "\uFEFFhéy\n")
puts File.read(path, encoding: "bom|utf-8"), File.read(path, encoding: "UTF-8").bytesize
p File.read(path, mode: "rb").encoding, File.read(path, mode: "r:utf-8").encoding, File.read(path, binmode: true).encoding
p File.read(path, 2).bytes, File.read(path, 2, 3).bytes, File.read(path, nil, 3).bytesize, File.read(path, 4, 100), File.read(path, 0, 100)
p IO.read(path, encoding: Encoding::UTF_8).valid_encoding?
p Src.new.read(1, encoding: 2)
begin
  File.read(path, -1)
rescue ArgumentError => e
  p e.message
end
begin
  File.read("/tmp/none.txt", encoding: "UTF-8")
rescue Errno::ENOENT => e
  p e.class
end
