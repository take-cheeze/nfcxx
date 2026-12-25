# frozen_string_literal: true

# V8 through mini_racer: values both ways, a Ruby block called from JavaScript, its errors, and a script stopped by its timeout
require 'mini_racer_extension'
c = MiniRacer::Context.new
p c.eval("1 + 2"), c.eval("'\\u4f60\\u{1f600}'").bytes, c.eval("2n ** 70n"), c.eval("new Date(5000)").to_i
p c.eval("[1, 'two', 3.5, null, {a: true}]")
c.eval("function add(a, b) { return a + b }")
p c.call("add", 3, 4), c.call("add", "x", "é").bytes
c.attach("rb.hello", proc { |x| "hi #{x}" })
p c.eval("rb.hello('v8')")
begin
  c.eval("throw new Error('boom')")
rescue MiniRacer::RuntimeError => e
  p e.class, e.message.lines.first.chomp
end
begin
  c.eval("1 +")
rescue MiniRacer::ParseError => e
  p e.class
end
t = MiniRacer::Context.new(timeout: 50)
begin
  t.eval("while (true) {}")
rescue MiniRacer::ScriptTerminatedError => e
  p e.class
end
t.dispose
c.dispose
p :done
