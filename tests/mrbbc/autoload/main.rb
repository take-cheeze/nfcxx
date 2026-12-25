# frozen_string_literal: true

# Files that wait for the first use of their constant (Module#autoload), as Zeitwerk sets a Rails application up, and files that are
# loaded by path (Rails' initializers): tests/bc2cpp/mrbbc_deferred_files.rb builds it with each of them as FILE#D.
require_relative "boot"
def lib(name) = File.expand_path("lib/#{name}", __dir__)

# Zeitwerk's: the program's own require sees the file of an autoload
module Kernel
  alias_method :first_require, :require
  def require(path)
    if File.directory?(path)
      LOG << "directory #{File.basename(path)}"
      Object.const_set(:Space, Module.new)
      Space.autoload(:Room, File.join(path, "room.rb"))
      return true
    end
    done = first_require(path)
    LOG << "required #{File.basename(path)} #{done}"
    done
  end
end

class User
  def self.who = "top user"
end
Object.autoload(:Post, lib("post.rb"))
Object.autoload(:Chat, lib("chat.rb"))
Object.autoload(:Never, lib("never.rb"))
Object.autoload(:Space, lib("space"))
autoload :Plain, lib("plain.rb")

LOG << "ready"
p Object.autoload?(:Post) == lib("post.rb"), Object.const_defined?(:Post), Object.autoload?(:User)
p Post.new.title
p Object.autoload?(:Post), Object.const_defined?(:Post)
p Chat.name, Chat::Thread.new.owner
module Chat
  def self.again = User.who
end
p Chat.again
p Plain::VALUE
p Space::Room.new.to_s[0, 13], Space.name

# a class body of the constant's name requires the file first
Object.autoload(:Reopened, lib("reopened.rb"))
class Reopened
  def second = 2
end
p Reopened.new.first + Reopened.new.second

# by a computed name, and by a subclass
Object.autoload(:Computed, lib("computed.rb"))
p Object.const_get(:Computed).new.value
class Outer
  autoload :Inner, File.expand_path("lib/inner.rb", __dir__)
end
class Under < Outer
  def read = Inner::HERE
end
p Under.new.read

# a file that does not define its constant
Object.autoload(:Liar, lib("liar.rb"))
begin
  Liar
rescue NameError => e
  puts e.message
end

settings = { count: 0 }
SETTINGS = settings
2.times { load File.expand_path("init/setup.rb", __dir__) }
p SETTINGS
p require(lib("post.rb")), require(lib("late.rb")), require(lib("late"))
begin
  load "/nowhere/at/all.rb"
rescue LoadError => e
  puts e.message
end
p $LOADED_FEATURES.include?(lib("late.rb"))

# a file of no statement
p require(lib("blank.rb")), require(lib("blank"))

# by a name below the load path, as gems do
$LOAD_PATH.unshift(File.expand_path("lib", __dir__))
p require("named/part"), require("named/part.rb"), PART
class Outer
  autoload :Relative, "named/relative"
end
p Outer::Relative.new.class

# by a path that the program computes from its own file's
%w[one].each { |name| p require_relative("lib/adapters/#{name}"), Adapters.const_get(name.capitalize).new.name }

# an explicit namespace: Module#const_added sets the autoloads of what is in it before its body reads them (Zeitwerk)
module Namespaces
  WAITING = {}
  def const_added(name)
    child, path = WAITING.delete(name)
    const_get(name, false).autoload(child, File.expand_path(path, __dir__)) if child
    super
  end
  Module.prepend(self)
end
Object.autoload(:Chamber, lib("chamber.rb"))
Namespaces::WAITING[:Chamber] = [:Seat, "lib/chamber/seat.rb"] # (the autoload was a const_added too)
p Chamber.new.seats
# remove_const of a constant whose file waits loads nothing, and a class of the name is a new one
Object.autoload(:Unwanted, lib("never.rb"))
p Object.const_defined?(:Unwanted), Object.send(:remove_const, :Unwanted), Object.const_defined?(:Unwanted)
class Unwanted
  def self.own = :own
end
p Unwanted.own
puts LOG
