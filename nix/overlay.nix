# nfcxx, and nfcxxStdenv: a stdenv whose CC is nfcc and whose CXX is nfcxx (docs/notes/nix-package.md)
final: prev: {
  nfcxx = final.callPackage ./package.nix { };
  nfcxxHost = final.nfcxx.override { hostOnly = true; };

  nfcxxStdenv = final.stdenv.override (old: {
    extraNativeBuildInputs = (old.extraNativeBuildInputs or [ ]) ++ [ (final.callPackage ./hook.nix { nfcxx = final.nfcxxHost; }) ];
    allowedRequisites = null; # nixpkgs' list for its own stdenv, which has no nfcxx
  });

  # nfcxxIncremental { } PACKAGE: one of nfcxxStdenv, whose compiles are derivations of their own (docs/notes/nix-incremental.md)
  nfcxxIncremental = final.callPackage ./incremental { nfcxx = final.nfcxxHost; };
}
