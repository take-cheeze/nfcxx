# The parts of nfcxx that take long to build and that few changes touch, each a derivation of the files that it is built from
# (docs/notes/nix-package.md, "Caching"): $out/share/nfcxx has their build/.
{
  lib,
  stdenv,
  fetchgit,
  fetchurl,
  cmake,
  git,
  glibc,
  ninja,
  python3,
  ruby,
  unzip,
  xz,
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
  # stage NAME FILES COMMANDS: COMMANDS run in $root, which has FILES of this repository. What they build holds the paths of its tables, so
  # it is built where it stays.
  stage =
    name: files: commands:
    stdenv.mkDerivation (stageAttrs name files commands);
  stageAttrs =
    name: files: commands: {
      inherit name;
      src = lib.fileset.toSource {
        root = ../.;
        fileset = lib.fileset.unions files;
      };
      strictDeps = true;
      nativeBuildInputs = [ cmake git ninja python3 ruby ];
      dontConfigure = true;
      dontInstall = true;
      buildPhase = ''
        runHook preBuild
        root=$out/share/nfcxx
        mkdir -p $root
        cp -r . $root/
        cd $root
        export HOME=$TMPDIR CMAKE_BUILD_PARALLEL_LEVEL=$NIX_BUILD_CORES PATHB_JOBS=$NIX_BUILD_CORES
        ${commands}
        # what only the build needs
        rm -rf scripts tools be
        find build -name CMakeFiles -prune -exec rm -r {} +
        find build \( -name CMakeCache.txt -o -name '*.ninja' -o -name '.ninja_*' -o -name cmake_install.cmake -o -name '*.log' \) -delete
        runHook postBuild
      '';
    };
  archive = name: fetchurl { inherit (pins.${name}) url sha256; };
  # "nfcxx nix": SQLite, zstd, AWS-LC, nghttp2 and curl are put where their setup scripts look before they download
  nixTool = stdenv.mkDerivation (
    let
      attrs = stageAttrs "nfcxx-nix-tool" [ ../tools/nix ../lib/ast/nix ../scripts/setup-sqlite.rb ../scripts/setup-zstd.rb ../scripts/setup-curl.rb ] ''
        mkdir -p build/sqlite/src build/zstd build/curl-src
        unzip -q -j ${archive "sqlite"} '*/sqlite3.c' '*/sqlite3.h' -d build/sqlite/src
        cp ${archive "zstd"} build/zstd/${baseNameOf pins.zstd.url}
        ${lib.concatMapStrings (n: "cp ${archive n} build/curl-src/${baseNameOf pins.${n}.url}\n") [ "aws-lc" "nghttp2" "curl" ]}
        # the bundles' scripts call nfcc with its gcc backend: here that is the stdenv's compiler, so that no file of nfcxx is an input
        printf '#!%s\nexec cc -fwrapv -fno-strict-aliasing "$@"\n' "$(command -v bash)" > nfcc
        chmod +x nfcc
        patchShebangs --build scripts
        ninja -j$NIX_BUILD_CORES -C tools/nix
        cp build/curl/LICENSE.* build/
        rm -r build/nfcnix.o build/sqlite build/zstd build/curl build/curl-src nfcc
        test -x build/nfcnix
      '';
    in
    attrs // {
      nativeBuildInputs = attrs.nativeBuildInputs ++ [ unzip ];
      buildInputs = [ xz ];
      # AWS-LC builds with -Werror, and a newer gcc with nixpkgs' _FORTIFY_SOURCE warns about its memcpy calls
      env.NIX_CFLAGS_COMPILE = "-Wno-error=stringop-overflow";
    }
  );
  # a front end: SCRIPT builds it from 3rd/edg, of which its tables stay
  frontEnd = name: files: script: clean: stage name files ''
    mkdir 3rd
    cp -r ${edg} 3rd/edg
    chmod -R u+w 3rd
    patchShebangs --build scripts 3rd/edg/{util,dev_tools}
    # EDG's programs are linked statically. The others have to find libc.so before libc.a, and on arm64 only these flags name its directory
    # (in buildInputs, libc.a would be first).
    NIX_LDFLAGS="$NIX_LDFLAGS -L${glibc.out}/lib -L${glibc.static}/lib" ${script}
    rm -r 3rd/edg/{src,lib_src,dev_tools} ${clean}
  '';
  toolSources = [ ../tools/pathb-cg ../tools/qbe-as ../tools/weak-symbols ];
  cudaSource = ../tools/cuda-rewrite; # not in nfcxxHost (other-targets.json)
  repro = [ ../scripts/edg-repro.rb ../scripts/edg-repro.cmake ../be/nfcxx_repro.h ];
in
{
  inherit edg softfloat toolSources cudaSource nixTool;
  frontEndC = frontEnd "nfcxx-edg" (repro ++ [ ../scripts/setup-edg.sh ../scripts/edg-complex.sh ../be/nfcxx_c99_complex.c ]) "scripts/setup-edg.sh" "build/edg/repro-src";
  frontEndPathB = frontEnd "nfcxx-pathb" (repro ++ [ ../scripts/setup-pathb.sh ../be ])
    "PATHB_SOFTFLOAT_SRC=${softfloat} scripts/setup-pathb.sh" "build/pathb/tree build/softfloat-native";
  tools = stage "nfcxx-tools" (
    [ ../scripts/qbe-as.rb ../scripts/pathb-cg.rb ../be/nfcxx_repro.h ]
    ++ toolSources
  ) ''
    ruby scripts/qbe-as.rb
    ruby scripts/pathb-cg.rb
    ninja -C tools/weak-symbols
  '';
  cudaTool = stage "nfcxx-cuda-rewrite" [ cudaSource ] "ninja -C tools/cuda-rewrite";
}
