# nfcxx, and nfcxxStdenv: a stdenv whose CC is nfcc and whose CXX is nfcxx (docs/notes/nix-package.md)
final: prev: {
  nfcxx = final.callPackage ./package.nix { };

  nfcxxStdenv = final.stdenv.override (old: {
    extraNativeBuildInputs = (old.extraNativeBuildInputs or [ ]) ++ [ (final.callPackage ./hook.nix { }) ];
    allowedRequisites = null; # nixpkgs' list for its own stdenv, which has no nfcxx
  });
}
