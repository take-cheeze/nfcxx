# The setup hook of nfcxxStdenv. nixpkgs' wrapped gcc stays on PATH: nfcxx takes its headers from it and links with it.
{ makeSetupHook, nfcxx }:
makeSetupHook {
  name = "nfcxx-hook";
  propagatedBuildInputs = [ nfcxx ];
} ./hook.sh
