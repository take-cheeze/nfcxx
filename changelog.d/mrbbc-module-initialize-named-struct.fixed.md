mrbbc: a module function named `initialize` (a `def initialize` after a bare `module_function`) is callable on the
module (`Mod.initialize`) instead of raising as a private method, and `Struct.new("Name", :a, :b)`, Ruby 1.8's form
with a class name first, makes the struct of the members that follow instead of being refused. RPG Maker XP scripts use
both.
