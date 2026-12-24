path = "/tmp/mrbbc-fd-#{Process.pid}"
File.write(path, "x")
p File.delete(path)
File.write(path, "y"); Dir.mkdir(path + "d"); p Dir.delete(path + "d"), File.delete(path), File.exist?(path)
