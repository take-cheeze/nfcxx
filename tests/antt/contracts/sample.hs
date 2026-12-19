-- And in Haskell: --@ or {-@ ... @-}.
--@ from std.Nat use ℕ, ◌≤◌
--@ fn double (n : ℕ) : ℕ
--@ ensures { n ≤ result }
double :: Int -> Int
double n = n * 2

{-@
from std.Bool use Bool
from std.Path use ◌≡◌
fn flag (b : Bool) : Bool
requires { b ≡ b }
@-}
