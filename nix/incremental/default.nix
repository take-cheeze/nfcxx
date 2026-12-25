# nfcxxIncremental PACKAGE: a package of nfcxxStdenv whose compiles are derivations of their own, so that after a change only those that read a
# changed file run again (docs/notes/nix-incremental.md). Needs the experimental feature ca-derivations.
{
  lib,
  makeSetupHook,
  nfcxx,
  nfcxxStdenv,
  ruby,
  runCommandLocal,
  runCommandWith,
  runtimeShell,
}:
{
  units ? 64, # into how many derivations the sources are shared out
}:
package:
let
  rb = "${ruby}/bin/ruby --disable=gems";
  script = ./units.rb;
  wrappers = runCommandLocal "nfcxx-units" { } ''
    mkdir -p $out/bin
    for c in nfcxx nfcc; do
      printf '#!%s\nexec ${rb} ${script} cc ${nfcxx}/bin/%s "$@"\n' ${runtimeShell} $c > $out/bin/$c
      chmod +x $out/bin/$c
    done
  '';
  hook = makeSetupHook {
    name = "nfcxx-units-hook";
    substitutions = {
      inherit wrappers;
      ruby = rb;
      units = script;
    };
  } ./hook.sh;
  names = lib.genList (i: "unit${toString i}") units;

  # the package's own build up to its compiles, which are written down and not run
  plan = package.overrideAttrs (old: {
    outputs = (old.outputs or [ "out" ]) ++ [ "tree" ] ++ names;
    nativeBuildInputs = (old.nativeBuildInputs or [ ]) ++ [ hook ];
    preBuildPhases = (old.preBuildPhases or [ ]) ++ [ "nfcxxPlanPhase" ];
    nfcxxUnitNames = toString names;
    __contentAddressed = true;
    outputHashMode = "recursive";
    outputHashAlgo = "sha256";
  });

  # Named by its contents, a part of the plan that has not changed is the same path as before, and nothing is built from it again
  built = map (
    n:
    runCommandWith {
      name = "${lib.getName package}-${n}";
      stdenv = nfcxxStdenv;
      derivationArgs.slice = plan.${n};
    } "${rb} ${script} build $slice $out"
  ) names;
in
package.overrideAttrs (old: {
  nativeBuildInputs = (old.nativeBuildInputs or [ ]) ++ [ hook ];
  env = (old.env or { }) // {
    NFCXX_UNITS = toString built;
    NFCXX_UNIT_TREE = plan.tree;
    NFCXX_UNIT_RENAMES = toString (map (o: "${plan.${o}}=${placeholder o}") (old.outputs or [ "out" ]));
  };
  passthru = (old.passthru or { }) // {
    nfcxxPlan = plan;
    nfcxxUnits = built;
  };
})
