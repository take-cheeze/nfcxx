# a program with a library of nixpkgs, built with nfcxxStdenv (tests/nix-package/run.sh)
{ pkgs }:
pkgs.nfcxxStdenv.mkDerivation {
  name = "nfcxx-prog";
  src = ./src;
  buildInputs = [ pkgs.zlib ];
  CXXFLAGS = "-O2 -g";
  installFlags = [ "PREFIX=${placeholder "out"}" ];
}
