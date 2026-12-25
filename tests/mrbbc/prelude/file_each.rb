# IO#each of an open File (each_line), and Enumerable's methods on its lines
path = "/tmp/mrbbc-file-each-#{Process.pid}"
File.write(path, "nameserver 10.0.0.1\n# comment\nsearch a b\nlast")
File.open(path, "rb") do |f|
  f.each do |line|
    line.sub!(/[#;].*/, "")
    keyword, *args = line.split(/\s+/)
    next unless keyword
    p [keyword, args]
  end
end
File.open(path) { |f| p f.map(&:chomp) }
File.open(path) { |f| p f.select { |line| line.include?("s") }.size, f.read }
def each_of(list, &block) = list.each(&block)
File.open(path) { |f| each_of(f) { |line| break p(line) } }
File.delete(path)
