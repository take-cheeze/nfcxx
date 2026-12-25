File.write("/tmp/mrbbc_readlines_chomp.txt", "a\nb\n\nc")
p File.readlines("/tmp/mrbbc_readlines_chomp.txt", chomp: true)
p File.readlines("/tmp/mrbbc_readlines_chomp.txt")
f = "/tmp/mrbbc_readlines_chomp.txt"
File.write("/tmp/mrbbc_readlines_chomp.txt", "x\r\n\r\n\n"); p File.readlines(f, chomp: true), File.readlines(f, chomp: false)
p File.exist?(f) ? File.readlines(f, chomp: true).size : 0
File.delete(f)
