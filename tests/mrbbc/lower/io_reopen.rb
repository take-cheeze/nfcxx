# reopening IO, File and Dir (ActiveSupport's core_ext/object/json.rb `class IO; def as_json`): the class is the runtime's own; the
# reopening itself runs (the lowering tests have no host layer, so a read of the IO constant is not made here)
class IO
  def as_json(options = nil) = "io"
end
class File
  def self.marker = :file_marker
end
class Dir
  def self.marker = :dir_marker
end
:reopened
