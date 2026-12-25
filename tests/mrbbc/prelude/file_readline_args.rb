# gets and readline of a File with a separator, a limit or chomp
File.write("/tmp/mrbbc_readline_args.txt", "ab\ncd\n\nef;gh;i\n")
class PRead
  def initialize(f) = @file = File.open(f, "rb")
  def readline(*args) = @file.readline(*args)
  def gets(*a, **k) = @file.gets(*a, **k)
end
f = PRead.new("/tmp/mrbbc_readline_args.txt")
p f.readline("\n"), f.readline, f.readline("\n").length, f.readline(";"), f.gets(";", 1), f.gets(2), f.gets(chomp: true), f.gets
begin; f.readline("\n"); rescue EOFError => e; p e.message; end
File.open("/tmp/mrbbc_readline_args.txt") { |g| p g.readline(chomp: true), g.gets(nil), g.gets("") ; g.rewind; p g.gets(""), g.gets("\n", chomp: true), g.gets(nil, 3) }
File.delete("/tmp/mrbbc_readline_args.txt")
