# The same in Ruby: the marker is #@.
#@ from std.Nat use ℕ, ◌≤◌
#@ fn add (a b : ℕ) : ℕ
#@ ensures { a ≤ result }
def add(a, b) = a + b
