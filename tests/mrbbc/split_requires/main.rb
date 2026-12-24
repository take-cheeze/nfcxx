# frozen_string_literal: true

# Files that require another one after code of their own (tests/bc2cpp/mrbbc_split_requires.rb)
ORDER = []
require_relative 'errors'
require_relative 'parser'
require_relative 'shared_locals'
require_relative 'visibility'
require_relative 'autoloads'
require_relative 'leaves_early'
require_relative 'stays'
p ORDER, AssociationError.new.message, Parser::Default.new("a").run, Parser::KEYS, Parser::Default.name
p ORDER.frozen?, "lit".frozen?, Parser::AFTER.frozen?
begin
  Parser.fail_late
rescue RuntimeError => e
  p e.message
end
p Hidden.new.respond_to?(:secret), Hidden.new.shown
p Autoloads.tracker, Autoloads::LAST
p EARLY, Early.found, STAYS
