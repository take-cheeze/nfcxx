{
  description = "nfcxx, a C++ compiler driver, and a stdenv that builds packages with it (docs/notes/nix-package.md)";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs =
    { self, nixpkgs }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" ];
      forAll = nixpkgs.lib.genAttrs systems;
      pkgsOf = system: nixpkgs.legacyPackages.${system}.extend self.overlays.default;
    in
    {
      # nfcxx and nfcxxStdenv, for another flake's nixpkgs
      overlays.default = import ./nix/overlay.nix;

      packages = forAll (system: rec {
        inherit (pkgsOf system) nfcxx;
        default = nfcxx;
      });

      # nixpkgs with them: nix build .#legacyPackages.x86_64-linux.nfcxxStdenv
      legacyPackages = forAll pkgsOf;

      devShells = forAll (system: {
        default = (pkgsOf system).mkShell.override { stdenv = (pkgsOf system).nfcxxStdenv; } { };
      });

      # packages of nixpkgs built with nfcxx, with their own tests
      checks = forAll (system: import ./nix/checks.nix (pkgsOf system));
    };
}
