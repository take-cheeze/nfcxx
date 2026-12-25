# a project with what nfcxxIncremental has to look out for (tests/nix-package/incremental.sh). EDIT is run in its source.
{ pkgs, edit ? "" }:
pkgs.nfcxxStdenv.mkDerivation {
  name = "units-prog";
  src = ./src;
  nativeBuildInputs = [ pkgs.cmake pkgs.ninja ];
  postPatch = edit;
}
