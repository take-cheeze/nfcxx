# after every other hook: the wrapped gcc's sets CC and CXX as well
nfcxxCompilers() {
    export CC=nfcc CXX=nfcxx
    # a program that nfcxx's own back end does not build is an error, not another compiler's output: unset it for the gcc backend's help
    export NFCXX_PATHB_FALLBACK=${NFCXX_PATHB_FALLBACK-none}
    # __FILE__ in a header (assertions, std::regex) names the header's store path, which would make the compiler and every -dev output a
    # run-time dependency of the program: the hash is taken out, as nixpkgs' gcc does
    local dir maps=
    for dir in $(printf '%s\n' "$(g++ -print-file-name=include)" $NIX_CFLAGS_COMPILE $(cat "$NIX_CC"/nix-support/*-cflags) |
        grep -o "$NIX_STORE/[^/]*" | sort -u); do
        maps+="-fmacro-prefix-map=$dir=$NIX_STORE/eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee-${dir#"$NIX_STORE"/*-}"$'\n'
    done
    export NFCXX_PREFIX_MAP=$maps${NFCXX_PREFIX_MAP-}
}
postHooks+=(nfcxxCompilers)
