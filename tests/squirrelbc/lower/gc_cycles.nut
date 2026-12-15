// Cycles that nothing outside the graph holds, made by the thousand: a table that holds itself, an instance whose field holds
// the instance, and a closure that holds itself through its outer variable. The cycle collector frees them as the loop goes,
// so the memory stays flat (checked under valgrind, not by this test). A cycle that is held from outside survives every
// collection: `keep` is a local of the main frame and `h` is held by a closure that the main frame holds.
function holder() {
  local h = {};
  h.self <- h;
  h.k <- 5;
  return function() { return h.self.k; };
}
class Node {
  next = null;
}
local get = holder();
local keep = {};
keep.self <- keep;
keep.k <- 7;
local total = 0;
local i = 0;
while (i < 20000) {
  local t = {};
  t.self <- t;
  local n = Node();
  n.next = n;
  local f = null;
  f = function(k) { if (k == 0) return 0; return f(k - 1) + 1; };
  total = total + f(3);
  i = i + 1;
}
return total + keep.self.k + get();
