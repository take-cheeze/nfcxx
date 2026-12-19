# CONST_ROM: frozen Arrays and Hashes holding String literals are static objects when the program never changes those Strings
# (the lowering's const_rom_strings_kept); one whose Strings a program method changes stays the heap's
class Audio
  DIRS = ["", "Music", "Audio/BGM"].freeze
  EXTS = [".ogg", ".wav"].freeze
  NAMES = { bgm: "Music", se: "Sound" }.freeze
  MUTATED = ["a", "b"].freeze

  def self.paths(name)
    out = []
    DIRS.each do |d|
      EXTS.each { |e| out << (d.empty? ? name + e : "#{d}/#{name}#{e}") }
    end
    out
  end

  def self.dir(kind) = NAMES[kind]
  def self.known?(e) = EXTS.include?(e)
  def self.grow(s) = s << "!"
end

r = [Audio.paths("x"), Audio.dir(:se), Audio.known?(".wav"), Audio::EXTS.first.upcase, Audio::DIRS.map(&:size)]
r << Audio::DIRS.frozen? << Audio::DIRS[1].frozen?
Audio.grow(Audio::MUTATED.first)
r << Audio::MUTATED
r
