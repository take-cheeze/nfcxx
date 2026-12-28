# nfcxx as a package: the driver, its two front ends and its code generators, for the host (docs/notes/nix-package.md).
{
  lib,
  stdenv,
  callPackage,
  makeWrapper,
  ruby,
  # only what compiles for the host: of nfcxxStdenv, whose packages are built again when a file of its compiler has changed
  hostOnly ? false,
}:
let
  stages = callPackage ./stages.nix { };
  # what the driver runs for other targets and languages, and what belongs to other programs: patterns of names in scripts/, and directories
  # of lib/ and tools/. A file that none has is in the package. tests/driver-nix-host compiles without them.
  other = lib.importJSON ./other-targets.json;
  scripts =
    if hostOnly then
      lib.fileset.unions (
        map (n: ../scripts + "/${n}") (
          lib.filter (n: !lib.any (p: builtins.match p n != null) other.scripts) (lib.attrNames (builtins.readDir ../scripts))
        )
      )
    else
      ../scripts;
  libs = if hostOnly then lib.fileset.difference ../lib (lib.fileset.unions (map (d: ../lib + "/${d}") other.lib)) else ../lib;
in
stdenv.mkDerivation {
  pname = if hostOnly then "nfcxx-host" else "nfcxx";
  version = "0-unstable";

  src = lib.fileset.toSource {
    root = ../.;
    # (be and tools: runtime libraries are compiled from be, and a tool is compared with its sources)
    fileset = lib.fileset.unions ([ ../nfcxx ../nfcc ../LICENSE ../be scripts libs ] ++ stages.toolSources ++ lib.optional (!hostOnly) stages.cudaSource);
  };

  strictDeps = true;
  nativeBuildInputs = [ makeWrapper ruby ];

  dontConfigure = true;
  buildPhase = ''
    runHook preBuild
    root=$out/share/nfcxx
    mkdir -p $root/3rd $root/build
    cp -r . $root/
    ${lib.optionalString hostOnly "cp ${./no-helpers.rb} $root/scripts/nfcxx-mrbbc.rb"}
    patchShebangs --build $root/nfcxx $root/nfcc $root/scripts
    ln -s ${stages.frontEndC}/share/nfcxx/3rd/edg $root/3rd/edg
    for stage in ${stages.frontEndC} ${stages.frontEndPathB} ${stages.tools} ${lib.optionalString (!hostOnly) stages.cudaTool}; do
      ln -s $stage/share/nfcxx/build/* $root/build/
    done
    ${lib.optionalString (!hostOnly) ''
      # copied: "nfcxx nix" finds its Ruby parts in the scripts/ beside the build/ that it is in
      cp ${stages.nixTool}/share/nfcxx/build/nfcnix ${stages.nixTool}/share/nfcxx/build/LICENSE.* $root/build/
      # (by its path: whoever runs this may have no ruby)
      substituteInPlace $root/scripts/nfcxx-nix-helper --replace-fail 'RUBY:-ruby' "RUBY:-$(command -v ruby)"
    ''}
    find $root -exec touch -h -d @1 {} + # as in the store: a tool that is older than its sources would be built again
    export HOME=$TMPDIR
    cd $root
    ruby scripts/ehshim.rb
    ruby scripts/pathb-ldrt.rb
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    mkdir -p $out/bin
    # the host's compiler and linker: a stdenv's own when there is one
    for b in nfcxx nfcc; do
      makeWrapper $root/$b $out/bin/$b --suffix PATH : ${lib.makeBinPath [ stdenv.cc stdenv.cc.bintools ]}
    done
    runHook postInstall
  '';

  doInstallCheck = true;
  installCheckPhase = ''
    runHook preInstallCheck
    cd $TMPDIR
    printf '#include <vector>\n#include <cstdio>\nint main() { std::vector<int> v{1, 2}; try { v.at(2); } catch (...) { puts("caught"); } }\n' > t.cpp
    printf '#include <stdio.h>\nint main(void) { puts("C"); return 0; }\n' > t.c
    export NFCXX_PATHB_FALLBACK=none
    $out/bin/nfcxx -O2 t.cpp -o t && [ "$(./t)" = caught ]
    $out/bin/nfcxx -O2 -flto t.cpp -o t && [ "$(./t)" = caught ]
    $out/bin/nfcxx --backend=gcc t.cpp -o t && [ "$(./t)" = caught ]
    $out/bin/nfcc -O2 t.c -o t && [ "$(./t)" = C ]
    $out/bin/nfcxx -g -fsanitize=address,undefined t.cpp -o t && [ "$(./t)" = caught ]
    $out/bin/nfcxx -shared -fPIC t.cpp -o t.so
    $out/bin/nfcxx -fopenmp -pthread t.cpp -o t && [ "$(./t)" = caught ]
    ${lib.optionalString (!hostOnly) ''
      # (no user namespace in the sandbox: only that it is there and needs no building)
      HOME=$TMPDIR $out/bin/nfcxx nix --version
    ''}
    runHook postInstallCheck
  '';

  passthru = { inherit stages; };

  meta = {
    description = "C++ compiler driver over the EDG front end, with its own code generator";
    homepage = "https://github.com/take-cheeze/nfcxx";
    license = lib.licenses.mit;
    mainProgram = "nfcxx";
    platforms = [ "x86_64-linux" "aarch64-linux" ];
  };
}
