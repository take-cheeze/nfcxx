#!/usr/bin/env bash
# Fetch the ILAssembler the CIL backend (NFCXX_BACKEND=cil) writes its program with, into build/cil/ilasm. The binary is
# the native ilasm from the dotnet/runtime tooling, on NuGet: runtime.linux-x64.microsoft.netcore.ilasm for x86-64 and
# runtime.linux-arm64.microsoft.netcore.ilasm for aarch64 (same version, same layout in the package). The .NET runtime
# that runs the program is separate: install the .NET 8 (or later) runtime, `dotnet` on PATH.
exec "$(dirname "$0")/setup-cil.rb" "$@"
