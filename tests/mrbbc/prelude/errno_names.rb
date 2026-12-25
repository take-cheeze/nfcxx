# the Errno classes of the host, two names of one code included, and their messages
p Errno::EINPROGRESS, Errno::EWOULDBLOCK, Errno::EOPNOTSUPP, Errno::EHOSTDOWN, Errno::ESHUTDOWN
p Errno::EINPROGRESS.new("x"), Errno::ECONNREFUSED.new.message, Errno::ETIMEDOUT.new("a").message
p Errno::EWOULDBLOCK.equal?(Errno::EAGAIN), Errno::EINPROGRESS.superclass
begin
  raise Errno::EALREADY, "connect"
rescue Errno::EINPROGRESS, Errno::EALREADY => e
  puts e.message
end
begin
  Errno::ENOSUCHNAME
rescue NameError => e
  puts e.message
end
class Refused < Errno::ECONNREFUSED; end
begin
  raise Refused
rescue SystemCallError => e
  p e.class, e.message
end
p IO::EWOULDBLOCKWaitReadable, IO::EINPROGRESSWaitWritable.ancestors.include?(IO::WaitWritable)
