# Derivations without nixpkgs, whose paths run.sh knows from stock Nix 2.34.6.
let
  sh = args: derivation ({ system = "x86_64-linux"; builder = "/bin/sh"; } // args);
in
rec {
  simple = sh { name = "simple"; args = [ "-c" "echo hi > $out" ]; };
  multi = sh { name = "multi"; outputs = [ "out" "dev" ]; args = [ "-c" "echo ${simple} > $out; echo $out > $dev" ]; };
  uses = sh { name = "uses"; dep = multi.dev; src = ./data.txt; file = builtins.toFile "f" "text ${./data.txt}"; };
  structured = sh { name = "structured"; __structuredAttrs = true; list = [ "a" "b c" ]; set.k = 1.5; yes = true; none = null; dep = simple;
    args = [ "-c" ". $NIX_ATTRS_SH_FILE; echo $yes; read -r x < $NIX_ATTRS_JSON_FILE; echo $x" ]; };
  fixed = sh { name = "fixed"; outputHash = "sha256-mOpuTyFvL7S2n/+bOkSELDhobKaF8/VdxIxdP7EQe+Q="; outputHashAlgo = null; outputHashMode = "flat"; args = [ "-c" "echo hi > $out" ]; };
  tree = sh { name = "tree"; outputHash = "0000000000000000000000000000000000000000000000000000"; outputHashAlgo = "sha256"; outputHashMode = "recursive"; };
  sha1 = sh { name = "sha1"; outputHash = "da39a3ee5e6b4b0d3255bfef95601890afd80709"; outputHashAlgo = "sha1"; user = fixed; };
}
