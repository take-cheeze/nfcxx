- mrbbc lowerer: type facts gain a boolean kind (`true`, `false`) and receiver-class facts: `self` in an instance method of a
  class, and a top-level class's constant or `Class#new` of it, are proved to be an instance or the class object. The facts
  are recorded only in closed-world programs that never rebind a method or a constant at run time. `--report-facts` lists
  each send's receiver fact.
