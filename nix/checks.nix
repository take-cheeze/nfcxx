# Packages of nixpkgs, unchanged but for the stdenv, with their own tests
pkgs:
let
  with' = name: (pkgs.${name}.override { stdenv = pkgs.nfcxxStdenv; }).overrideAttrs { doCheck = true; };
in
pkgs.lib.genAttrs [ "tinyxml-2" "pugixml" "fmt" "snappy" "jsoncpp" "leveldb" "yaml-cpp" "double-conversion" "rapidfuzz-cpp" "graphite2" "ninja" "expat" ] with'
