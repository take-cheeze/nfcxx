# CONST_ROM objects: constants set to a frozen literal Array, Hash or String of immediates are static objects
# (mrbbc_setconst_rom compares the literal it is given); mutation stays an error, and unfrozen literals stay the heap's
class K
  MODES = [:switch, :variable, :map].freeze
  NUMS = [1, -2, 3, nil, true, false].freeze
  TABLE = { a: 1, b: 2, c: nil }.freeze
  NAME = "static name".freeze
  OPEN = [1, 2]
  EMPTY = [].freeze
  def self.modes = MODES
end

r = [K::MODES, K::NUMS, K::TABLE, K::NAME, K::EMPTY]
r << K::MODES.frozen? << K::TABLE.frozen? << K::NAME.frozen? << K::MODES.equal?(K.modes)
r << K::MODES.index(:map) << K::TABLE[:b] << K::TABLE.key?(:c) << K::NAME.upcase << K::NAME.size
r << K::NUMS.count(nil) << K::MODES.map(&:to_s) << K::TABLE.to_a.last << (K::NAME + "!") << K::MODES.freeze.size
r << (begin; K::MODES << :x; rescue FrozenError; :frozen_ary; end)
r << (begin; K::TABLE[:d] = 4; rescue FrozenError; :frozen_hash; end)
r << (begin; K::NAME << "x"; rescue FrozenError; :frozen_str; end)
K::OPEN << 3
r << K::OPEN << K::MODES.dup.push(:y) << K::TABLE.merge(d: 4).size << K::NAME.dup.concat("?")
r
