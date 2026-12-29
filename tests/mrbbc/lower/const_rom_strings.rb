# CONST_ROM: a frozen Array or Hash of String literals is a static object when the program never changes those Strings
# (the lowering's const_rom_strings_kept, a taint of the constant's reads over the closed world). DIRS, EXTS and NAMES are
# only read (iterations, an index, a method's return value, String builtins that make new values), so they are static. The
# Strings of the other three are changed, so those stay the heap's and the change is made: MUTATED's through a method's
# parameter, STORED's through another Array that was given one, SENT's by a send of a computed name. run.sh counts the
# static ones (3; 2 when a line that changes a String of EXTS is added; none with --no-const-rom or as a module).
# (An element is taken by index here: `first` and `last` may give an Array, and the taint then refuses a String method.)
class Audio
  DIRS = ["", "Music", "Audio/BGM"].freeze
  EXTS = [".ogg", ".wav"].freeze
  NAMES = { bgm: "Music", se: "Sound" }.freeze
  MUTATED = ["a", "b"].freeze
  STORED = ["c", "d"].freeze
  SENT = ["e", "f"].freeze

  def self.paths(name)
    out = []
    DIRS.each do |d|
      EXTS.each { |e| out << (d.empty? ? "#{name}#{e}" : "#{d}/#{name}#{e}") }
    end
    out
  end

  def self.dir(kind) = NAMES[kind]
  def self.known?(e) = EXTS.include?(e)
  def self.grow(s) = s << "!"
  def self.store(list) = list << STORED[1]
  def self.each_sent(name) = SENT.each { |s| s.__send__(name, "?") }
end

paths = Audio.paths("x")
Audio.grow(Audio::MUTATED.first)
list = Audio.store([])
list[0] << "+"
Audio.each_sent(:concat)
r = [paths, Audio.dir(:se), Audio.known?(".wav"), Audio::EXTS[0].upcase, Audio::DIRS.map(&:size), Audio::NAMES.keys]
r += [Audio::DIRS.frozen?, Audio::DIRS[1].frozen?, Audio::NAMES.frozen?, Audio::NAMES[:bgm].frozen?]
r += [Audio::MUTATED, Audio::STORED, Audio::SENT, list]
r
