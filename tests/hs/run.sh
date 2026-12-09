#!/usr/bin/env bash
# Haskell inputs (experimental, docs/notes/haskell.md): nfcc translates a .hs Main module with MicroHs (scripts/setup-microhs.sh)
# and compiles the C, with MicroHs's runtime, through its own pipeline. Needs that build first.
#   NFCXX_BACKEND=pathb|gcc   (default: pathb, strict: no fallback to gcc)
cd "$(dirname "$0")/../.."
root=$PWD; nfcc=$root/nfcc
export NFCXX_BACKEND=${NFCXX_BACKEND:-pathb}
[ -x "$root/build/microhs/home/.mcabal/bin/mhs" ] || { echo "FAIL: MicroHs is missing; run scripts/setup-microhs.sh" >&2; exit 1; }
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
pass=0; fail=0
ok() { echo "ok   $1"; pass=$((pass + 1)); }
bad() { echo "FAIL $1: $2"; fail=$((fail + 1)); }
# build NAME ARGS...: nfcc ARGS..., output in $out
build() { local name=$1; shift; out=$("$nfcc" "$@" 2>&1) || { bad "$name" "$(tail -5 <<<"$out" | tr '\n' ' ')"; return 1; }; }
# expect NAME PROGRAM WANT: the program's standard output is WANT
expect() {
  local got; got=$("$2" 2>&1)
  [ "$got" = "$3" ] && ok "$1" || bad "$1" "got: $(head -c 300 <<<"$got" | tr '\n' '|') want: $(tr '\n' '|' <<<"$3")"
}

# 1. Prelude, IORef, Integer (bignum), Data.List
mkdir -p "$tmp/1"
cat > "$tmp/1/Hello.hs" <<'EOF'
module Main where
import Data.IORef
import Data.List (sort, foldl')
main :: IO ()
main = do
  putStrLn "hello from haskell"
  r <- newIORef (0 :: Int)
  mapM_ (\x -> modifyIORef r (+ x)) [1 .. 100]
  readIORef r >>= print
  print (sort [3, 1, 2 :: Int], product [1 .. 25 :: Integer])
  print (foldl' (+) 0 [1 .. 1000000 :: Int])
EOF
build "hello" "$tmp/1/Hello.hs" -o "$tmp/1/hello" && expect "hello: Prelude, IORef, Integer, foldl'" "$tmp/1/hello" \
"hello from haskell
5050
([1,2,3],15511210043330985984000000)
500000500000"

# 2. Several modules: Main imports a module next to it; type classes, records, laziness
mkdir -p "$tmp/2/Geo"
cat > "$tmp/2/Geo/Shape.hs" <<'EOF'
module Geo.Shape (Shape(..), HasArea(..), primes) where
data Shape = Circle { radius :: Double } | Rect { w :: Double, h :: Double } deriving (Show, Eq)
class HasArea a where
  area :: a -> Double
instance HasArea Shape where
  area (Circle r) = 3 * r * r
  area (Rect a b) = a * b
primes :: [Int]
primes = sieve [2 ..] where sieve (p : xs) = p : sieve [x | x <- xs, x `mod` p /= 0]
EOF
cat > "$tmp/2/Main.hs" <<'EOF'
module Main (main) where
import Geo.Shape
main :: IO ()
main = do
  let shapes = [Circle 1, Rect { w = 2, h = 3 }]
  mapM_ (print . area) shapes
  print (shapes !! 1)
  print (take 10 primes)
EOF
build "modules" "$tmp/2/Main.hs" -o "$tmp/2/prog" && expect "modules: an imported module, classes, records, an infinite list" \
  "$tmp/2/prog" "3.0
6.0
Rect {w = 2.0, h = 3.0}
[2,3,5,7,11,13,17,19,23,29]"

# 3. The FFI: Haskell calls a C function compiled in the same command
mkdir -p "$tmp/3"
cat > "$tmp/3/Ffi.hs" <<'EOF'
module Main where
import Foreign.C.Types
foreign import ccall "scale3" c_scale3 :: CInt -> CInt
main :: IO ()
main = print (map c_scale3 [1, 2, 14])
EOF
cat > "$tmp/3/scale.c" <<'EOF'
int scale3(int x) { return 3 * x; }
EOF
build "ffi" "$tmp/3/Ffi.hs" "$tmp/3/scale.c" -o "$tmp/3/ffi" && expect "ffi: foreign import ccall of a C function" "$tmp/3/ffi" "[3,6,42]"

# 4. -c, then a link of the object with --hs-runtime
if build "-c then link" -c "$tmp/1/Hello.hs" -o "$tmp/1/hello.o" &&
   build "-c then link" "$tmp/1/hello.o" --hs-runtime -o "$tmp/1/hello-linked"; then
  expect "-c then link with --hs-runtime" "$tmp/1/hello-linked" "$("$tmp/1/hello" 2>&1)"
fi

# 5. Exceptions and the exit status
mkdir -p "$tmp/5"
cat > "$tmp/5/Exit.hs" <<'EOF'
module Main where
import Control.Exception
import System.Exit
main :: IO ()
main = do
  r <- try (evaluate (1 `div` (0 :: Int)))
  case r of
    Left e -> putStrLn ("caught: " ++ show (e :: ArithException))
    Right v -> print v
  exitWith (ExitFailure 3)
EOF
if build "exit" "$tmp/5/Exit.hs" -o "$tmp/5/exit"; then
  got=$("$tmp/5/exit"); st=$?
  [ "$got" = "caught: divide by zero" ] && [ $st = 3 ] && ok "exceptions and exitWith" \
    || bad "exceptions and exitWith" "status $st, output: $got"
fi

# 6. A type error fails the build and names the .hs source
mkdir -p "$tmp/6"
printf 'module Main where\nmain :: IO ()\nmain = putStrLn (1 + True)\n' > "$tmp/6/Bad.hs"
if out=$("$nfcc" "$tmp/6/Bad.hs" -o "$tmp/6/bad" 2>&1); then
  bad "type error" "the build succeeded"
else
  grep -q 'Bad.hs' <<<"$out" && [ ! -e "$tmp/6/bad" ] && ok "a type error fails the build at the .hs source" \
    || bad "type error" "$(head -3 <<<"$out" | tr '\n' ' ')"
fi

# 7. Two Main modules in one command are refused
if out=$("$nfcc" "$tmp/1/Hello.hs" "$tmp/2/Main.hs" -o "$tmp/two" 2>&1); then
  bad "two .hs inputs" "accepted"
else
  grep -q 'one Haskell Main module per command' <<<"$out" && ok "two .hs inputs are refused" || bad "two .hs inputs" "$out"
fi

# 8. A literate Haskell Main module (.lhs)
mkdir -p "$tmp/8"
printf 'Bird-track literate source.\n\n> module Main where\n> main :: IO ()\n> main = print (sum [1 .. 10 :: Int])\n' > "$tmp/8/Lit.lhs"
build "lhs" "$tmp/8/Lit.lhs" -o "$tmp/8/lit" && expect "a literate .lhs Main module" "$tmp/8/lit" "55"

# 9. Installed packages: containers, mtl (with transformers), and text (part of MicroHs's base install)
mkdir -p "$tmp/9"
cat > "$tmp/9/Pkgs.hs" <<'EOF'
module Main where
import qualified Data.Map.Strict as M
import qualified Data.Set as S
import qualified Data.Text as T
import Control.Monad.State
main :: IO ()
main = do
  let m = M.fromListWith (+) [(w, 1 :: Int) | w <- words "a b a c b a"]
  print (M.toList m, S.toList (S.fromList "mississippi"))
  print (evalState (mapM (\x -> modify (+ x) >> get) [1 .. 5 :: Int]) 0)
  putStrLn (T.unpack (T.toUpper (T.intercalate (T.pack ", ") (map T.pack ["x", "y"]))))
EOF
build "packages" "$tmp/9/Pkgs.hs" -o "$tmp/9/pkgs" && expect "packages: containers, mtl, text" "$tmp/9/pkgs" \
'([("a",3),("b",2),("c",1)],"imps")
[1,3,6,10,15]
X, Y'

# 10. nfcxx: a Haskell Main module and C++ in one command, the FFI through a header next to the .hs source
mkdir -p "$tmp/10"
cat > "$tmp/10/Main.hs" <<'EOF'
module Main where
import Foreign.C.Types
foreign import ccall "vecsum.h vec_sum" vecSum :: CInt -> CInt
main :: IO ()
main = print (vecSum 10)
EOF
printf 'int vec_sum(int);\n' > "$tmp/10/vecsum.h"
cat > "$tmp/10/vs.cpp" <<'EOF'
#include <numeric>
#include <vector>
extern "C" int vec_sum(int n) { std::vector<int> v(n); std::iota(v.begin(), v.end(), 1); return std::accumulate(v.begin(), v.end(), 0); }
EOF
nfcc=$root/nfcxx build "nfcxx mixed" "$tmp/10/Main.hs" "$tmp/10/vs.cpp" -o "$tmp/10/mix" &&
  expect "nfcxx: a .hs Main module and a .cpp in one command (FFI through a header)" "$tmp/10/mix" "55"
cd "$tmp/10"
if nfcc=$root/nfcxx build "nfcxx -c" -c Main.hs && nfcc=$root/nfcxx build "nfcxx -c" -c vs.cpp &&
   nfcc=$root/nfcxx build "nfcxx -c" Main.o vs.o --hs-runtime -o mix-sep; then
  expect "nfcxx: -c of .hs and .cpp, then a link with --hs-runtime" "$tmp/10/mix-sep" "55"
fi
cd "$root"

# 11. A package with its own C sources (cpu: System.Cpuid calls cbits/cpuid.c), which mhs's C command names and the driver takes
mkdir -p "$tmp/11"
cat > "$tmp/11/Cpu.hs" <<'EOF'
module Main where
import System.Cpuid (cpuid)
main :: IO ()
main = do
  (a, _, _, _) <- cpuid 0
  putStrLn (if a > 0 then "cpuid ok" else "cpuid zero")
EOF
build "package C sources" "$tmp/11/Cpu.hs" -o "$tmp/11/cpu" && expect "a package's C sources (cpu's cbits)" "$tmp/11/cpu" "cpuid ok"
if out=$("$nfcc" -c "$tmp/11/Cpu.hs" -o "$tmp/11/cpu.o" 2>&1); then
  bad "-c with package C sources" "accepted"
else
  grep -q 'have C sources' <<<"$out" && ok "-c of a program whose packages have C sources is refused" \
    || bad "-c with package C sources" "$(head -3 <<<"$out" | tr '\n' ' ')"
fi

echo "hs ($NFCXX_BACKEND): $pass passed, $fail failed"
[ $fail = 0 ]
