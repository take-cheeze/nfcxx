// A returned closure that calls itself: its outer variable is closed with the closure in it, so the two hold each other.
// The cycle is not freed (see docs/notes/squirrelbc-pathb.md); the result is what matters here.
function make() {
  local f = null;
  f = function(n) { if (n == 0) return 0; return f(n - 1) + 1; };
  return f;
}
local g = make();
return g(5);
