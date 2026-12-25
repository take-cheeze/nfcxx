# frozen_string_literal: true
q = "#{__dir__}/lazy_next.rb"
p File.read(q).size > 0, __dir__ == File.dirname(q)
