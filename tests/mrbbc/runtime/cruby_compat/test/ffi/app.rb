# The program side of the ffi test (ffi 1.17.4's C extension, unmodified, built against the layer): C functions of libc are
# looked up with DynamicLibrary, made callable with FFI::Function (libffi's ffi_call), and called with Ruby values
# converted to and from C. (A Ruby block as a C function pointer, a libffi closure, is not in this test: see the README.)
# Only the extension is loaded, not lib/ffi.rb, so the program uses the C methods. run.sh runs it under CRuby with the
# extension built by mkmf, and lowered by mrbbc with the extension built against the layer; the outputs must be the same.

def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

libc = FFI::DynamicLibrary.open('libc.so.6', FFI::DynamicLibrary::RTLD_LAZY)
show('library') { libc.class }
show('find missing') { libc.find_function('no_such_function_here').class }

abs = FFI::Function.new(FFI::Type::INT32, [FFI::Type::INT32], libc.find_function('abs'))
show('abs(-42)') { abs.call(-42) }
show('abs(7)') { abs.call(7) }

strlen = FFI::Function.new(FFI::Type::ULONG, [FFI::Type::POINTER], libc.find_function('strlen'))
text = FFI::MemoryPointer.from_string('hello, ffi')
show('strlen') { strlen.call(text) }
show('text bytes') { text.get_bytes(0, 5) }
show('text string') { text.get_string(0) }

# memory written through the C pointer and read back by C: a real buffer (put_bytes and get_bytes, the layer's
# accessors of a Memory's bytes, with Array#pack for the 32-bit integers)
buf = FFI::MemoryPointer.new(4, 5)
buf.put_bytes(0, [9, -3, 4, 0, 7].pack('l<*'))
show('buffer') { buf.get_bytes(0, 20).unpack('l<*') }

# libc's memcpy writes into a second buffer: a C function's effect on memory the program reads back
memcpy = FFI::Function.new(FFI::Type::POINTER, [FFI::Type::POINTER, FFI::Type::POINTER, FFI::Type::ULONG],
                           libc.find_function('memcpy'))
copy = FFI::MemoryPointer.new(1, 20)
memcpy.call(copy, buf, 20)
show('copied by C') { copy.get_bytes(0, 20).unpack('l<*') }

show('null?') { FFI::Pointer::NULL.null? }
show('pointer size') { text.type_size }

# super of a prepended module's method into the extension's (lib/ffi/function.rb's RegisterAttach), and the methods attach defines
module Registered
  def attach(mod, name)
    (@@names ||= []) << name
    super
  end

  def self.names = @@names
end
FFI::Function.prepend(Registered)

module LibC
end
show('attach') { abs.attach(LibC, 'abs').equal?(abs) }
show('attached') { [LibC.abs(-3), Registered.names] }

# the extension asks a module whether it responds to its own singleton method, and to one it gets from a module it extends
module Converter
  def native_type(type = nil) = type ? @native_type = type : @native_type
  def to_native(value, _ctx) = value
end
module Doubled
  extend Converter
  native_type FFI::Type::INT32
  def self.from_native(value, _ctx) = value * 2
end
module NoConverter
end
mapped = FFI::Type::Mapped.new(Doubled)
show('mapped type') { mapped.native_type == FFI::Type::INT32 }
show('mapped result') { FFI::Function.new(mapped, [FFI::Type::INT32], libc.find_function('abs')).call(-21) }
show('no converter') { FFI::Type::Mapped.new(NoConverter) }
