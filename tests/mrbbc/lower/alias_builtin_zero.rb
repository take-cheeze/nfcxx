# an alias of a builtin with no argument that a send of a run-time name does not list (round, floor, frozen?, object_id), and
# round with digits; the TypeError of a visibility name that is neither a Symbol nor a String
class Integer; alias r round; end
class Float; alias r round; alias fl floor; alias tr truncate; end
class K
  alias fr frozen?
  alias oid object_id
  def m; 1; end
  E = [(begin; private 3; rescue TypeError => e; e.message; end), (begin; public nil; rescue TypeError => e; e.message; end),
       (begin; protected 1.5, :m; rescue TypeError => e; e.message; end), (begin; private [:m, K]; rescue TypeError => e; e.message; end)]
end
k = K.new
[5.r, 2.5.r, -2.5.r, 2.7.fl, 2.9.tr, 2.567.r(2), k.fr, k.oid == k.object_id, K::E]
