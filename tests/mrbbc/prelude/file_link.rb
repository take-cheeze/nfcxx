# frozen_string_literal: true

# File.link: a second name of a file, and its errors
from = "/tmp/mrbbc_file_link.#{Process.pid}"
to = "#{from}.b"
File.write(from, "text")
p File.link(from, to), File.read(to), File.symlink?(to)
begin
  File.link(from, to)
rescue Errno::EEXIST => e
  p e.message.sub(to, "TO")
end
begin
  File.link("/nonexistent/a", "/nonexistent/b")
rescue Errno::ENOENT => e
  p e.message
end
File.delete(from, to)
