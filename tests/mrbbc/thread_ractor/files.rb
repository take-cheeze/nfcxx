# ThreadRactor blocks that are the first of the program to open a File (tests/mrbbc/lower/thread_ractor_basic.rb says how
# such blocks run; tests/bc2cpp/mrbbc_host_io.rb builds this on the runtime with worker threads and files): the methods of an
# open File are the runtime's to define at the first one, and it defines them before a worker starts, as no thread defines a
# method while one runs. files.want is CRuby 4.0's output with Ractor and r.value in ThreadRactor's place.
dir = ENV["TMPDIR"] || "/tmp"
paths = ThreadRactor.make_shareable([0, 1, 2].map { |k| "#{dir}/thread_ractor_files.#{Process.pid}.#{k}" })
rs = [0, 1, 2].map do |k|
  ThreadRactor.new do
    File.open(paths[k], "wb") { |io| 3.times { |i| io.write("lane #{k} line #{i}\n") } }
    k
  end
end
done = rs.map { |r| r.value }
texts = paths.map { |p| File.read(p) }
paths.each { |p| File.delete(p) }
p [done, texts]
