# BODY_NOTES with a const_get (body_notes.rb has the static cases): the Strings of a frozen Array are changed by bodies that
# read no constant by name, one with a literal name and one with a computed name, so the Arrays stay the heap's whatever
# the notes of the bodies that do read them say.
class DynFiller
  def one(a) = a + 1
  def two(a) = one(a) * 2
  def three(a) = [one(a), two(a)]
end

class DynWords
  KEPT = ["a", "b"].freeze
  VIA_GET = ["e", "f"].freeze
  VIA_NAME = ["i", "j"].freeze

  def self.kept = KEPT.join("-") + KEPT[0].upcase
  def self.got = VIA_GET.join
  def self.named = VIA_NAME.join
end

class DynFar
  def sneak = DynWords.const_get(:VIA_GET).last << "?"
  def named(n) = DynWords.const_get(n).first << "#"
end

r = [DynFiller.new.three(1), DynWords.kept]
DynFar.new.sneak
DynFar.new.named(:VIA_NAME)
DynFar.new.named("KEPT".to_sym)
r << DynWords.got << DynWords.named << DynWords.kept << DynWords::KEPT.frozen?
r
