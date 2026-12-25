# FileUtils.mkdir_p with a mode, remove_entry and remove_entry_secure
require "fileutils"
class Shed; def mkdir_p(x) = 1; def remove_entry(x) = 2; end
top = "/tmp/fileutils_modes_#{Process.pid}"
p FileUtils.mkdir_p("#{top}/a/b", mode: 0o700) == ["#{top}/a/b"]
p [top, "#{top}/a", "#{top}/a/b"].map { |d| File.stat(d).mode.to_s(8) }
FileUtils.mkdir_p("#{top}/a", mode: 0o755)
p File.stat("#{top}/a").mode.to_s(8)
FileUtils.mkdir_p("#{top}/c")
File.write("#{top}/a/b/f", "x")
FileUtils.remove_entry("#{top}/a/b/f")
p Dir.children("#{top}/a/b")
FileUtils.remove_entry("#{top}/a")
p Dir.children(top), File.directory?("#{top}/c")
FileUtils.remove_entry_secure(top)
p File.exist?(top)
begin
  FileUtils.remove_entry("#{top}/none")
rescue Errno::ENOENT
  p :none
end
FileUtils.remove_entry("#{top}/none", true)
