#!/usr/bin/env ruby
# frozen_string_literal: true

# Prints the C table of mrbrt.c's builtin_params: the public instance methods each core class or module owns, with the
# parameters CRuby gives them (Method#parameters), in the parameter-list text of mrb_lower.cpp's param_shape ("L", then
# " kind" or " kind:name" per parameter). mrbbc_instance_method and mrbbc_method_new answer a builtin method of these
# classes from it; a name it lacks is NameError (public_instance_method) or refused. The text is CRuby 3.3's; regenerate
# with `ruby scripts/gen-mrbbc-builtin-params.rb` and paste the output between the BUILTIN_PARAMS markers.
CLASSES = [BasicObject, Kernel, Object, Comparable, Enumerable, Numeric, Integer, Float, String, Symbol, Array, Hash, Range,
           NilClass, TrueClass, FalseClass, Time].freeze

CLASSES.each do |c|
  names = c.public_instance_methods(false).sort
  # Object's own public ones are Kernel's (public_instance_methods(false) of Object is empty on 3.3 apart from a few)
  names.each do |n|
    m = c.public_instance_method(n)
    next unless m.owner == c
    shape = (["L"] + m.parameters.map { |k, nm| nm ? "#{k}:#{nm}" : k.to_s }).join(" ")
    puts "    {#{c.name.inspect}, #{n.to_s.inspect}, #{shape.inspect}},"
  end
end
