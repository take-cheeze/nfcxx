# FileUtils.cp: a new file gets the source's mode, one that is there keeps its own (and is truncated)
require "fileutils"

File.write("plain", "1")
File.write("program", "22")
File.write("long", "333333")
File.chmod(0o755, "program")
File.chmod(0o640, "long")
FileUtils.cp("plain", "program")
FileUtils.cp("program", "new")
FileUtils.cp("plain", "long")
%w[program new long].each do |name|
  puts "#{name} #{File.read(name)} #{File.executable?(name)}"
end
system("ls -l program new long | cut -c1-10")
