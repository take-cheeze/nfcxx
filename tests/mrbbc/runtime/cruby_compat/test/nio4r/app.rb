# nio4r's C extension (nio4r_ext.c with the bundled libev, unmodified; not its Ruby part), under CRuby and lowered: the
# NIO::ByteBuffer and NIO::Selector calls that need no IO object (a Monitor takes one, and the runtime has no file
# descriptors to select on)
def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

buf = NIO::ByteBuffer.new(8)
show('new') { [buf.capacity, buf.size, buf.position, buf.limit, buf.remaining, buf.full?] }
show('put') { [buf << 'A', buf << 'BC'].map { |b| b.position } }
show('inspect') { buf.inspect.split(' @')[1..] }
show('flip') { buf.flip; [buf.position, buf.limit, buf.remaining] }
show('get 2') { buf.get(2) }
show('get rest') { buf.get }
show('fetch') { buf[1] }
show('rewind') { buf.rewind; buf.position }
show('mark reset') { buf.position = 1; buf.mark; buf.position = 2; buf.reset; buf.position }
show('limit set') { buf.limit = 2; [buf.limit, buf.remaining] }
show('compact') { buf.clear; buf << 'xyz'; buf.flip; buf.get(1); buf.compact; [buf.position, buf.limit] }
show('each') do
  b = NIO::ByteBuffer.new(4)
  b << 'ab'
  b.flip
  seen = []
  b.each { |x| seen << x }
  seen
end
show('overflow') { b = NIO::ByteBuffer.new(1); b << 'a'; b << 'b' }
show('underflow') { NIO::ByteBuffer.new(2).get(1) }
show('mark unset') { NIO::ByteBuffer.new(2).reset }
show('position range') { NIO::ByteBuffer.new(2).position = 9 }
show('full?') { b = NIO::ByteBuffer.new(2); b << 'a' << 'b'; b.full? }

show('backends') { NIO::Selector.backends.class }
sel = NIO::Selector.new
show('selector') { [sel.closed?, sel.empty?, sel.backend.class] }
show('select timeout') { sel.select(0.01) }
show('wakeup') { sel.wakeup; sel.select(0) }
sel.close
show('closed') { [sel.closed?, sel.empty?] }
show('select after close') { sel.select(0) }
