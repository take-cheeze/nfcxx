# derivations whose output paths are those of their contents, impure ones, and derivations made by derivations
{ system ? builtins.currentSystem }:
let
  sh = name: args: script: derivation ({ inherit name system; builder = "/bin/sh"; PATH = "/bin"; args = [ "-e" "-c" script ]; } // args);
  ca = { __contentAddressed = true; outputHashMode = "recursive"; outputHashAlgo = "sha256"; };
  text = ca // { outputHashMode = "text"; };
  hi = { outputHash = "sha256-mOpuTyFvL7S2n/+bOkSELDhobKaF8/VdxIxdP7EQe+Q="; outputHashAlgo = null; outputHashMode = "flat"; };
in rec {
  one = sh "one" ca "echo one > $out";
  self = sh "self" ca "mkdir $out; echo $out/x > $out/x; ln -s $out/x $out/l";
  multi = sh "multi" (ca // { outputs = [ "out" "dev" "lib" ]; inherit one; })
    "echo $dev $one > $out; mkdir $dev; echo $lib $dev > $dev/f; echo lib > $lib";
  big = sh "big" (ca // { outputs = [ "out" "dev" ]; builder = "/bin/bash"; }) ''
    s=xyzabcdefghijkl; for i in 1 2 3 4 5 6 7 8 9 10 11 12 13; do s=$s$s; done
    for i in 1 2 3; do echo $out; echo $s; echo $dev; done > $out; echo $dev $s $dev > $dev'';
  flat = sh "flat" (ca // { outputHashMode = "flat"; outputHashAlgo = "sha1"; }) "echo flat > $out";
  text1 = sh "text" (text // { inherit one; }) "echo $one > $out";
  user = sh "user" { inherit one; m = multi.dev; } "echo $one $m > $out";                 # its path is not known before
  user2 = sh "user2" (ca // { inherit user; }) "echo $user > $out";
  cut = tag: sh "cutdep" (ca // { inherit tag; }) "echo $tag >&2; echo const > $out";       # the same from different ones
  cutuser = tag: sh "cutuser" (ca // { dep = cut tag; }) "echo $dep > $out";
  c1 = cutuser "a"; c2 = cutuser "b";
  fixed = sh "fixed" (hi // { inherit one; }) "echo hi > $out";
  structured = sh "structured" (ca // { __structuredAttrs = true; inherit one; builder = "/bin/bash";
    args = [ "-c" ". \"$NIX_ATTRS_SH_FILE\"; echo $one > \${outputs[out]}" ]; }) "";
  run = sh "run" ca "mkdir -p $out/bin; echo '#!/bin/sh' > $out/bin/run; echo echo ran >> $out/bin/run; chmod +x $out/bin/run";
  read = builtins.readFile one + (import (sh "expr" ca "echo '{ a = \"imported\"; }' > $out")).a;
  random = sh "random" ca "cat /proc/sys/kernel/random/uuid > $out";
  flatref = sh "flatref" (ca // { outputHashMode = "flat"; inherit one; }) "echo $one > $out";
  textself = sh "textself" text "echo $out > $out";
  flatdir = sh "flatdir" (ca // { outputHashMode = "flat"; }) "mkdir $out";
  cycle = sh "cycle" (ca // { outputs = [ "out" "dev" ]; }) "echo $dev > $out; echo $out > $dev";
  refs = sh "refs" (ca // { inherit one; disallowedReferences = [ one ]; }) "echo $one > $out";
  off = sh "one" { __contentAddressed = false; __impure = false; } "echo one > $out";
  plain = sh "one" { } "echo one > $out";
  # input-addressed ones, to rewrite
  leaf = sh "leaf" { } "echo leaf > $out";
  ia = sh "ia" { inherit leaf; } "mkdir $out; echo $out/x $leaf > $out/x; ln -s $leaf $out/l; echo '#!/bin/sh' > $out/run; chmod +x $out/run";
  top = sh "top" { inherit ia; src = builtins.toFile "src" "src"; } "echo $ia $src > $out";

  imp = sh "imp" { __impure = true; } "cat /proc/sys/kernel/random/uuid > $out; cut -d: -f1 /proc/net/dev >&2";
  on = sh "on" { __impure = true; inherit imp; } "read x < $imp; echo $x > $out";
  pureOn = sh "pureOn" { inherit imp; } "cat $imp > $out";
  fixedOn = sh "fixed" (hi // { inherit imp; }) "echo hi > $out";
  both = sh "both" (ca // { __impure = true; }) "echo > $out";

  hello = sh "hello" ca "echo hello > $out";
  drvText = d: builtins.unsafeDiscardOutputDependency d.drvPath;
  make = sh "hello.drv" text "cat ${drvText hello} > $out";                                 # makes the derivation "hello"
  make2 = sh "hello.drv.drv" text "cat ${drvText make} > $out";
  s1 = builtins.outputOf make.outPath "out";
  s2 = builtins.outputOf (builtins.outputOf make2.outPath "out") "out";
  known = builtins.outputOf (drvText plain) "out";
  dyn = sh "dyn" ca "cat ${s1} ${s2} > $out; echo dyn >> $out";
  dynIa = sh "dynIa" { } "cat ${s1} > $out";
}
