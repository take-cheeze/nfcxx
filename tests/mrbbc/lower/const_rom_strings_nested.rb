# CONST_ROM, the nested values of const_rom_strings_kept: a value made from the constant may be a container of containers
# of its Strings (a partition, a zip, a slice, an Array literal that holds the constant, a Hash's pairs, a block's value),
# and what an index, a `first`, a `dig` or a block parameter of such a value gives is still followed. The K_ constants are
# only read through such values, so they are static objects. A String of each of the others is changed through one (the
# comment says which), so those stay the heap's and the change is made: a static one would be written in read-only memory.
# run.sh counts the static ones (6; none with --no-const-rom or as a module).
class Nest
  K_SLICE = ["a", "bb", "ccc"].freeze
  K_PART = ["d", "ee"].freeze
  K_WRAP = ["f", "gg"].freeze
  K_ZIP = ["h", "ii"].freeze
  K_PAIRS = { j: "k", l: "mm" }.freeze
  K_INDEX = ["n", "oo"].freeze

  PART = ["a1", "b1"].freeze
  WRAP = ["a2", "b2"].freeze
  ZIP = ["a3", "b3"].freeze
  SLICE = ["a4", "b4"].freeze
  SLICED = ["a5", "b5"].freeze
  CONS = ["a6", "b6"].freeze
  GROUP = ["a7", "b7"].freeze
  HTOA = { x: "a8", y: "b8" }.freeze
  EWI = ["a9", "b9"].freeze
  PROD = ["a10", "b10"].freeze
  MAP = ["a11", "b11"].freeze
  FMAP = ["a12", "b12"].freeze
  FILT = ["a13", "b13"].freeze
  MAPO = ["a14", "b14"].freeze
  PLUS = ["a15", "b15"].freeze
  HLIT = ["a16", "b16"].freeze
  TOH = ["a17", "b17"].freeze
  SORTBY = { x: "a18", y: "b18" }.freeze
  RANGE = ["a19", "b19"].freeze
  DIG = ["a20", "b20"].freeze
  DESTR = ["a21", "b21"].freeze
  BLKP = ["a22", "b22"].freeze
  RET = ["a23", "b23"].freeze
  BRK = ["a24", "b24"].freeze
  UPV = ["a25", "b25"].freeze
  ARG = ["a26", "b26"].freeze
  THEN = ["a27", "b27"].freeze
  UPLUS = ["a28", "b28"].freeze
  TVAL = ["a29", "b29"].freeze
  MERGE = { x: "a30", y: "b30" }.freeze
  SUM = ["a31", "b31"].freeze
  CALL = ["a32", "b32"].freeze
  HNEW = ["a33", "b33"].freeze
  SUPER = ["a34", "b34"].freeze
  ECHAR = ["a35", "b35"].freeze
  EACH = { x: "a36", y: "b36" }.freeze
  SPLAT = ["a37", "b37"].freeze

  def self.first_of
    RET.each { |s| return s }
    nil
  end

  def self.zeroth(list)
    list[0]
  end
end

class Base
  def pick
    Nest::SUPER[1]
  end
end

class Derived < Base
  def pick
    super
  end
end

# the reads that keep the K_ constants static
n = 0
Nest::K_SLICE.each_slice(2) { |pair| n += pair[0].size }
n += Nest::K_PART.partition { |s| s.size > 1 }[0][0].size
n += [Nest::K_WRAP][0][0].size + [Nest::K_WRAP].first.last.size
Nest::K_ZIP.zip([1, 2]).each { |pair| n += pair[0].size + pair[1] }
Nest::K_PAIRS.each { |_key, v| n += v.size }
n += Nest::K_PAIRS.to_a[1][1].size
i = 1
out = +""
out << Nest::K_INDEX[1][0] << Nest::K_INDEX[i].upcase << Nest::K_INDEX[i - 1].downcase

# the changes, each through a nested value
Nest::PART.partition { |s| s.empty? }[1][0] << "!"                 # an Array of Arrays
wrap = [Nest::WRAP]
wrap[0][0] << "!"                                                  # an Array literal that holds the constant
Nest::ZIP.zip([1, 2])[1][0] << "!"                                 # pairs
Nest::SLICE.each_slice(2) { |pair| pair[0] << "!" }                # a block parameter that is an Array of them
Nest::SLICED.each_slice(1).to_a[1][0] << "!"                       # an Enumerator's Array
Nest::CONS.each_cons(2) { |pair| pair[1] << "!" }
Nest::GROUP.group_by { |s| s.size }[2][0] << "!"                   # a Hash of Arrays
Nest::HTOA.to_a[0][1] << "!"                                       # a Hash's pairs
Nest::EWI.each_with_index.to_a[0][0] << "!"
Nest::PROD.product([1])[1][0] << "!"
Nest::MAP.map { |s| [s] }[0][0] << "!"                             # a block's value that holds an element
Nest::FMAP.flat_map { |s| [[s]] }[1][0] << "!"
Nest::FILT.filter_map { |s| [s] }[0][0] << "!"
[1].map { Nest::MAPO }[0][1] << "!"                                # a block of another receiver that gives the constant
plus = [[1]] + [Nest::PLUS]
plus[1][0] << "!"
lit = { a: Nest::HLIT }
lit[:a][1] << "!"                                                  # a Hash literal that holds the constant
Nest::TOH.to_h { |s| [s, s] }.first[1] << "!"
Nest::SORTBY.sort_by { |key, _v| key }[1][1] << "!"
Nest::RANGE[1..][0] << "!"                                         # a Range index gives a part of the Array
[[Nest::DIG]].dig(0, 0, 1) << "!"
da, _db = Nest::DESTR.partition { |s| s.size > 1 }
da[0] << "!"                                                       # a destructuring
Nest::BLKP.each_slice(2) { |a, _b| a << "!" }
Nest.first_of << "!"                                               # a block's `return` is its method's value
brk = [1].each { break Nest::BRK[1] }
brk << "!"                                                         # a break's value is the send's
upv = nil
[1].each { upv = Nest::UPV[0] }
upv << "!"                                                         # a block wrote the local
Nest.zeroth(Nest::ARG) << "!"                                      # `list[0]` of a parameter
Nest::THEN.then { |list| list[1] << "!" }
(+Nest::UPLUS[0]) << "!"                                           # +str of a String that is not frozen is the String
{ a: 1 }.transform_values { Nest::TVAL[0] }.first[1] << "!"
Nest::MERGE.merge({ x: "q" }) { |_key, old, _new| old << "!" }
Nest::SUM.sum([]) { |s| [[s]] }[1][0] << "!"
shout = ->(s) { s << "!" }
shout[Nest::CALL[0]]                                               # value[x] calls a Proc
memo = Hash.new { |_h, key| key }
memo[Nest::HNEW[1]] << "!"                                         # a default block gives the key back
Derived.new.pick << "!"                                            # super's value
Nest::ECHAR[0].each_char { |c| n += c.size } << "!"                # each_char gives its receiver
Nest::EACH.each { |pair| pair[1] << "!" }                          # a Hash's each: one parameter is the pair
one = [1]
Nest::SPLAT.__send__(:last, *one)[0] << "!"                        # a `last` sent by name with a splat: an Array
                                                                   # (a `last(*one)` itself is not lowered yet)

r = [n, out, Nest::K_SLICE, Nest::K_PART, Nest::K_WRAP, Nest::K_ZIP, Nest::K_PAIRS, Nest::K_INDEX]
r += [Nest::PART, Nest::WRAP, Nest::ZIP, Nest::SLICE, Nest::SLICED, Nest::CONS, Nest::GROUP, Nest::HTOA, Nest::EWI]
r += [Nest::PROD, Nest::MAP, Nest::FMAP, Nest::FILT, Nest::MAPO, Nest::PLUS, Nest::HLIT, Nest::TOH, Nest::SORTBY]
r += [Nest::RANGE, Nest::DIG, Nest::DESTR, Nest::BLKP, Nest::RET, Nest::BRK, Nest::UPV, Nest::ARG, Nest::THEN]
r += [Nest::UPLUS, Nest::TVAL, Nest::MERGE, Nest::SUM, Nest::CALL, Nest::HNEW, Nest::SUPER, Nest::ECHAR, Nest::EACH, Nest::SPLAT]
r
