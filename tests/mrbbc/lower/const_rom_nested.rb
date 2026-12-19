# CONST_ROM's ROM_LIT: frozen Arrays and Hashes of nested frozen ones, of constants the program defines once (A::B) and of
# their sums, as static objects. Items nobody froze stay the heap's, so a write to them works.
module Cmd
  CHOICE = 3
  BRANCH = CHOICE + 4
end

class K
  BASE = 10
  LIMIT = BASE * 2 - 1
  DIRS = { 8 => [0, -1].freeze, 2 => [0, 1].freeze, 4 => [-1, 0].freeze }.freeze
  CODES = [[:a, 1].freeze, [:b, 2].freeze, [].freeze].freeze
  SKIP = [Cmd::CHOICE, Cmd::BRANCH, LIMIT, BASE - 1, -BASE].freeze
  TO_END = { Cmd::CHOICE => SKIP, Cmd::BRANCH => [Cmd::CHOICE].freeze }.freeze
  PAIRS = { [1, 2].freeze => :x, [3, 4].freeze => [5, 6].freeze, 7 => { y: [8].freeze }.freeze }.freeze
  LABELS = ["one".freeze, "two".freeze].freeze
  LOOSE = { 1 => [7, 8], 2 => [9] }.freeze
  FIELDS = { boat: %i[boat_x boat_y].freeze, ship: %i[ship_x ship_y].freeze }.freeze
  HALVES = [BASE / 3, -BASE / 3, LIMIT / 4, 7 / -2].freeze
  SHARED = [1, 2].freeze
  TWICE = [SHARED, SHARED].freeze
  def self.dirs = DIRS
  def self.codes = CODES
end

r = []
r << K::DIRS << K::CODES << K::SKIP << K::TO_END << K::PAIRS << K::LABELS << K::LOOSE << K::FIELDS << K::HALVES
r << K::DIRS[8] << K::DIRS[8].frozen? << K::DIRS.frozen? << K::CODES[1].frozen? << K::CODES.equal?(K.codes)
r << K::DIRS.equal?(K.dirs) << K::PAIRS[[1, 2]] << K::PAIRS[[3, 4]] << K::PAIRS[7][:y] << K::PAIRS.key?([5, 6])
r << K::TO_END[3].equal?(K::SKIP) << K::TO_END[7] << K::LABELS[0].frozen? << K::LABELS.map(&:upcase)
r << K::LOOSE[1].frozen? << K::LOOSE.frozen? << K::TWICE << K::TWICE[0].equal?(K::TWICE[1])
dx, dy = K::DIRS[2]
r << dx << dy << K::DIRS.map { |k, v| [k, v.sum] }.sort << K::SKIP.sum << K::DIRS.keys.sort
r << K::FIELDS[:ship].frozen? << K::FIELDS[:boat].last
r << (begin; K::DIRS[8] << 1; rescue FrozenError; :frozen_inner; end)
r << (begin; K::DIRS[1] = [0, 0]; rescue FrozenError; :frozen_hash; end)
r << (begin; K::CODES << 1; rescue FrozenError; :frozen_ary; end)
r << (begin; K::PAIRS[[1, 2]] = 1; rescue FrozenError; :frozen_pairs; end)
r << (begin; K::LABELS[0] << "x"; rescue FrozenError; :frozen_label; end)
K::LOOSE[1] << 9
r << K::LOOSE << K::DIRS[8].dup.push(5) << K::CODES.dup << K::PAIRS.merge(1 => 2).size
400.times { |i| [i, i.to_s] }
r << K::DIRS[4] << K::SKIP.last << K::CODES.first
r
