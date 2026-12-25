# nfcxx as a package: the driver, its two front ends and its code generators, for the host (docs/notes/nix-package.md).
{
  lib,
  stdenv,
  fetchgit,
  cmake,
  git,
  glibc,
  makeWrapper,
  ninja,
  python3,
  ruby,
}:
let
  pins = lib.importJSON ./pins.json; # scripts/nix-pins.rb
  fetch =
    name:
    fetchgit (
      { inherit (pins.${name}) url rev hash; }
      // lib.optionalAttrs (pins.${name} ? dirs) { sparseCheckout = pins.${name}.dirs; }
    );
  edg = fetch "edg";
  softfloat = fetch "softfloat";
  tools = [ "cuda-rewrite" "pathb-cg" "qbe-as" "weak-symbols" ];
in
stdenv.mkDerivation {
  pname = "nfcxx";
  version = "0-unstable";

  src = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions ([ ../nfcxx ../nfcc ../LICENSE ../be ../lib ../scripts ] ++ map (t: ../tools + "/${t}") tools);
  };

  strictDeps = true;
  nativeBuildInputs = [ cmake git makeWrapper ninja python3 ruby ];

  # The front ends hold the paths of their tables: everything is built where it stays.
  dontConfigure = true;
  dontUseNinjaBuild = true;
  dontUseNinjaInstall = true;
  dontUseNinjaCheck = true;
  buildPhase = ''
    runHook preBuild
    root=$out/share/nfcxx
    mkdir -p $root/3rd
    cp -r . $root/
    cp -r ${edg} $root/3rd/edg
    chmod -R u+w $root
    patchShebangs --build $root/nfcxx $root/nfcc $root/scripts/*.{rb,sh} $(grep -lI '^#!/usr/bin/env ruby' $root/scripts/*) $root/3rd/edg/{util,dev_tools}
    export HOME=$TMPDIR NFCXX_SETUP_MRBBC_SCRIPTS=0 PATHB_SOFTFLOAT_SRC=${softfloat} PATHB_JOBS=$NIX_BUILD_CORES
    export CMAKE_BUILD_PARALLEL_LEVEL=$NIX_BUILD_CORES
    cd $root
    ruby scripts/qbe-as.rb
    ruby scripts/pathb-cg.rb
    # EDG's programs are linked statically. (In buildInputs, libc.a would be found before libc.so for the others.)
    (
      export NIX_LDFLAGS="$NIX_LDFLAGS -L${glibc.static}/lib"
      scripts/setup-edg.sh
      scripts/setup-pathb.sh
    )
    for tool in cuda-rewrite weak-symbols; do ninja -C tools/$tool; done
    ruby scripts/ehshim.rb
    ruby scripts/pathb-ldrt.rb
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    # what only the build needs
    find build -name CMakeFiles -prune -exec rm -r {} +
    find build tools \( -name CMakeCache.txt -o -name '*.ninja' -o -name '.ninja_*' -o -name cmake_install.cmake -o -name '*.log' \) -delete
    rm -r build/pathb/tree build/softfloat-native build/edg/repro-src 3rd/edg/{src,lib_src,dev_tools}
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
    runHook postInstallCheck
  '';

  passthru = { inherit edg softfloat; };

  meta = {
    description = "C++ compiler driver over the EDG front end, with its own code generator";
    homepage = "https://github.com/take-cheeze/nfcxx";
    license = lib.licenses.mit;
    mainProgram = "nfcxx";
    platforms = [ "x86_64-linux" ];
  };
}
