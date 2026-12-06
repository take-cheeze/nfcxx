# Struct.new of literal members with a block (lib/user_comm_screener.rb, lib/oneboxer.rb): the block runs with the new Struct
# class as self (CRuby's class_eval of it), so its defs are methods of the struct, which read the members by self call
Screener = Struct.new(:acting_user, :prefs) do
  def staff? = acting_user == :admin
  def user_ids = prefs.keys
  def for_user(id) = prefs[id]
  def ignoring?(id) = for_user(id) == :ignore
  private
  def hidden = 1
end
Doc = Struct.new(:doc, :changed) do
  def to_html = "<#{doc}>"
  def changed? = changed
end
s = Screener.new(:admin, { 1 => :ignore, 2 => :b })
d = Doc.new("p", true)
r = [s.staff?, s.user_ids, s.for_user(2), s.ignoring?(1), (s.hidden rescue $!.class), Screener.new(:x, {}).staff?]
r << d.to_html << d.changed? << Doc.new("a", false).changed?
r
