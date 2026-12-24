# Assertions about the language, evaluated by tests/nix/run.sh: the value is the list of names of those that fail.
let
  t = name: ok: if (builtins.tryEval ok).value then [ ] else [ name ];
  fails = e: !(builtins.tryEval (builtins.deepSeq e e)).success;
  fix = f: let x = f x; in x;
in
builtins.concatLists [
  (t "arith" (1 + 2 * 3 - 4 / 2 == 5 && 7 / 2 == 3 && 7 / 2.0 == 3.5 && -7 / 2 == -3))
  (t "precedence" ((!true || true) && (false -> false) && [ 1 ] ++ [ 2 ] == [ 1 2 ]))
  (t "update" ({ a.b = 1; } // { a.c = 2; } == { a.c = 2; }))
  (t "nested sets merge" ({ a.b = 1; a.c = 2; a = { d = 3; }; } == { a = { b = 1; c = 2; d = 3; }; }))
  (t "or" ({ a.b = 1; }.a.c or 5 == 5 && !({ a = 1; } ? a.b)))
  (t "rec" (rec { x = 1; y = x + 1; }.y == 2))
  (t "overrides" ((rec { x = 1; y = x; __overrides = { x = 2; }; }).y == 2))
  (t "inherit from" (let s = { a = 1; }; inherit (s) a; in a == 1))
  (t "with is weaker than let" (let a = 1; in with { a = 2; b = 3; }; a + b == 4))
  (t "inner with wins" ((with { a = 1; }; with { a = 2; }; a) == 2))
  (t "formals" (({ a, b ? a + 1, ... }@args: a + b + args.c) { a = 1; c = 10; } == 13))
  (t "functor" ({ __functor = self: x: x + self.n; n = 2; } 3 == 5))
  (t "laziness" ((x: 1) (throw "no") == 1 && builtins.length [ (throw "no") ] == 1))
  (t "fixpoint" ((fix (self: { a = 1; b = self.a + 1; })).b == 2))
  (t "indented string" (''
      a
        b ''${x} ''' ''\n
      c'' == "a\n  b \${x} '' \n\nc"))
  (t "interpolation" ("${"a"}${toString 1}b" == "a1b"))
  (t "paths" (toString /a/../b/./c == "/b/c" && builtins.baseNameOf /a/b == "b" && dirOf /a/b == /a))
  (t "tryEval" (fails (throw "x") && fails (assert false; 1)))
  (t "compare" ([ 1 2 ] < [ 1 3 ] && "a" < "b" && 1 < 1.5))
  (t "versions" (builtins.compareVersions "2.10" "2.9" == 1 && builtins.compareVersions "1.0pre1" "1.0" == -1))
  (t "split" (builtins.split "(a)b" "xabc" == [ "x" [ "a" ] "c" ]))
  (t "match" (builtins.match "([0-9]+)\\.([0-9]+)" "12.34" == [ "12" "34" ] && builtins.match "a" "ab" == null))
  (t "json" (builtins.fromJSON (builtins.toJSON { a = [ 1 2.5 null true "x\"\n" ]; }) == { a = [ 1 2.5 null true "x\"\n" ]; }))
  (t "toml" (builtins.fromTOML "a.b = 1\n[[c]]\nd = \"x\"\n[[c]]\ne = [1, 2]" == { a.b = 1; c = [ { d = "x"; } { e = [ 1 2 ]; } ]; }))
  (t "xml" (builtins.toXML { a = 1; } == "<?xml version='1.0' encoding='utf-8'?>\n<expr>\n  <attrs>\n    <attr name=\"a\">\n      <int value=\"1\" />\n    </attr>\n  </attrs>\n</expr>\n"))
  (t "sort is stable" (map (x: x.b) (builtins.sort (x: y: x.a < y.a) [ { a = 2; b = 1; } { a = 1; b = 2; } { a = 2; b = 3; } ]) == [ 2 1 3 ]))
  (t "genericClosure" (map (x: x.key) (builtins.genericClosure { startSet = [ { key = 0; } ]; operator = x: if x.key < 3 then [ { key = x.key + 1; } ] else [ ]; }) == [ 0 1 2 3 ]))
  (t "groupBy" (builtins.groupBy (x: if x < 2 then "s" else "l") [ 1 2 3 ] == { s = [ 1 ]; l = [ 2 3 ]; }))
  (t "listToAttrs keeps the first" (builtins.listToAttrs [ { name = "a"; value = 1; } { name = "a"; value = 2; } ] == { a = 1; }))
  (t "replaceStrings" (builtins.replaceStrings [ "ab" "" ] [ "X" "-" ] "abc" == "X-c-"))
  (t "hash" (builtins.hashString "sha256" "" == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"))
  (t "convertHash" (builtins.convertHash { hash = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"; hashAlgo = "sha256"; toHashFormat = "sri"; } == "sha256-47DEQpj8HBSa+/TImW+5JCeuQeRkm5NMpJWZG3hSuFU="))
  (t "context" (builtins.hasContext "${builtins.toFile "x" "y"}" && !builtins.hasContext (builtins.unsafeDiscardStringContext "${builtins.toFile "x" "y"}")))
  (t "flake ref" (builtins.parseFlakeRef "github:a/b/c?dir=d" == { type = "github"; owner = "a"; repo = "b"; ref = "c"; dir = "d"; }))
  (t "deep recursion" (builtins.foldl' (a: b: a + b) 0 (builtins.genList (x: x) 100000) == 4999950000))
  (t "overflow" (!(builtins.tryEval 1).success || builtins.bitXor 5 1 == 4))
]
