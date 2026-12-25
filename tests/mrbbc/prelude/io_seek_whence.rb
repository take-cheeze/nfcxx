# IO#seek with a whence
f = File.open(__FILE__, "rb")
p f.seek(0, IO::SEEK_END), f.pos == f.size, f.read(3)
p f.seek(4, IO::SEEK_SET), f.pos, f.seek(2, :CUR), f.pos, f.seek(-3, IO::SEEK_END), f.read.size, f.seek(1), f.pos
p File::SEEK_SET, IO::SEEK_CUR
begin
  f.seek(-1, IO::SEEK_SET)
rescue SystemCallError => e
  p e.class
end
f.close
