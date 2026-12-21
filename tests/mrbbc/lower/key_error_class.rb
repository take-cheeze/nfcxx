# KeyError is a class (an IndexError, a StandardError): a program raises it, rescues it by itself and through IndexError, and
# Hash#fetch of a missing key raises it. The .want is CRuby's (the message of fetch differs from the pinned mruby's, so it is not read).
def key_error_of(&block)
  block.call
rescue KeyError => e
  e.class
end
raised = begin
  raise KeyError, "boom"
rescue IndexError => e
  [e.class, e.message, e.is_a?(StandardError)]
end
result = [KeyError.superclass, KeyError.ancestors.include?(StandardError), raised, key_error_of { {}.fetch(:a) }, key_error_of { {a: 1}.fetch(:a) }, KeyError.new("m").message]
result
