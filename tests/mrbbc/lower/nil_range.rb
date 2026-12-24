# a Range with no bound, and include? of a beginless or endless Range of other values than numbers
def q
  yield
rescue TypeError => e
  e.message
end
all = (nil..nil)
[all, (nil...nil), (nil..1), all === 5, all === "a", all.cover?(1), all.include?(5), (case 5 when all then 1 else 2 end),
 (nil..1).include?(0), (1..nil).include?(3), (nil..1).include?(4), q { all.member?("x") }, q { ("a"..nil).include?("b") },
 q { (nil.."c").include?("b") }, 5.ord, [1, 2].map(&:ord)]
