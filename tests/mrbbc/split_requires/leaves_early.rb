# frozen_string_literal: true

# a `return` of a file's top level ends the file, not the program
EARLY = %w[before]
early_local = 1
class Early
  def self.found = [1, 2].each { |x| return x }
end
if defined?(EARLY)
  begin
    EARLY << "literal".frozen?.to_s
    return unless defined?(NotThere)
  ensure
    EARLY << "ensure#{early_local}"
  end
end
EARLY << "not reached"
