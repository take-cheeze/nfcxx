# CONST_ROM: a frozen Array or Hash of String literals is a static object when the program never changes those Strings
# (the lowering's const_rom_strings_kept, a taint of the constant's reads over the closed world). DIRS, EXTS and NAMES are
# only read (iterations, an index, `first` and `last` with no argument, a method's return value, String builtins that make
# new values), so they are static. The Strings of the others are changed, so those stay the heap's and the change is made:
# MUTATED's through a method's parameter, STORED's through another Array that was given one, SENT's by a send of a computed
# name; FIRST's through `first` and `last`, COUNTED's through the Array a `first` with an argument gives, SPLAT's through
# a `last` sent by name with a splat (a `first(*a)` itself is not lowered yet), PAIRS's (a Hash) through the pair its
# `first` gives, and JOINED's through a `first` whose receiver is the constant or an Array that holds it. run.sh counts
# the static ones (3; 2 when a line that changes a String of EXTS is added; none with --no-const-rom or as a module).
class Audio
  DIRS = ["", "Music", "Audio/BGM"].freeze
  EXTS = [".ogg", ".wav"].freeze
  NAMES = { bgm: "Music", se: "Sound" }.freeze
  MUTATED = ["a", "b"].freeze
  STORED = ["c", "d"].freeze
  SENT = ["e", "f"].freeze
  FIRST = ["g", "h"].freeze
  COUNTED = ["i", "j"].freeze
  SPLAT = ["k", "l"].freeze
  PAIRS = { m: "n", o: "p" }.freeze
  JOINED = ["q", "r"].freeze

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
  def self.joined(wrap) = (wrap ? [JOINED] : JOINED).first
end

paths = Audio.paths("x")
Audio.grow(Audio::MUTATED.first)
list = Audio.store([])
list[0] << "+"
Audio.each_sent(:concat)
Audio::FIRST.first << "1"
Audio::FIRST.last << "2"
Audio::COUNTED.first(1)[0] << "3"
one = [1]
Audio::SPLAT.__send__(:last, *one)[0] << "4"
Audio::PAIRS.first[1] << "5"
Audio.joined(true)[1] << "6"
r = [paths, Audio.dir(:se), Audio.known?(".wav"), Audio::EXTS.first.upcase, Audio::DIRS.map(&:size), Audio::NAMES.keys]
r += [Audio::DIRS.last.size, Audio::EXTS.last + "!", Audio::NAMES.first[1].size, Audio.joined(false).size]
r += [Audio::DIRS.frozen?, Audio::DIRS[1].frozen?, Audio::NAMES.frozen?, Audio::NAMES[:bgm].frozen?]
r += [Audio::MUTATED, Audio::STORED, Audio::SENT, list]
r += [Audio::FIRST, Audio::COUNTED, Audio::SPLAT, Audio::PAIRS.values, Audio::JOINED]
r
