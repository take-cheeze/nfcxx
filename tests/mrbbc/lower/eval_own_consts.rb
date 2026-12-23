# A method named eval that is not Kernel's changes no constant: the constants of the program stay static.
module Script
  def self.eval(text)
    "ran #{text}"
  end
end

module Codes
  WAIT = 11
  NAMES = %w[a b].freeze
end

def code(v)
  v == Codes::WAIT ? Codes::NAMES : Script.eval("x")
end

[code(11), code(12)]
