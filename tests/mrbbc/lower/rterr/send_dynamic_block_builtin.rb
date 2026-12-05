def dynamic_call(target, name, &block)
  target.__send__(name, &block)
end
dynamic_call([], :map) { 42 }
