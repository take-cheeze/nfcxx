# nfcc and nfcxx are units.rb's stand-ins, before the compilers on PATH
nfcxxUnits() {
    export PATH=@wrappers@/bin:$PATH
    local o
    NFCXX_UNIT_OUTPUTS=
    for o in $(getAllOutputNames); do NFCXX_UNIT_OUTPUTS+="${!o} "; done
    export NFCXX_UNIT_OUTPUTS
    # The phases before the build run once, in the plan; the package goes on from there
    eval "nfcxx$(declare -f runPhase | sed '1s/runPhase/RunPhase/')"
    runPhase() {
        if [ -n "${nfcxxUnitNames-}" ]; then
            [ -n "${nfcxxHasVars-}" ] || nfcxxVars
        elif [ -n "${NFCXX_UNIT_TREE-}" ] && [ -z "${nfcxxGoesOn-}" ]; then
            [ -e "$NFCXX_UNIT_TREE/tree.tar" ] || { nfcxxGoesOn=1; nfcxxRunPhase "$@"; return; }
            [ "$1" = buildPhase ] || return 0
            nfcxxGoesOn=1
            echo "nfcxx units: goes on from the plan's configured tree"
            @ruby@ @units@ restore "$NFCXX_UNIT_TREE" $NFCXX_UNIT_RENAMES
            source "$NIX_BUILD_TOP/.nfcxx-vars"
        fi
        nfcxxRunPhase "$@"
    }
}
postHooks+=(nfcxxUnits)

# The variables and functions of the shell: the first call keeps them, a second one prints what has changed
declare -gA nfcxxHad=()
nfcxxVars() {
    local nfcxxName nfcxxText nfcxxAll=()
    for nfcxxName in {a..z} {A..Z} _; do eval "nfcxxAll+=(\"\${!$nfcxxName@}\")"; done   # the stdenv's bash has no compgen
    for nfcxxName in "${nfcxxAll[@]}" $(declare -F | cut -d' ' -f3); do
        case $nfcxxName in
            nfcxx* | NFCXX_UNIT* | BASH* | _ | [A-Z]*PWD | PWD | LINENO | RANDOM | SRANDOM | SECONDS | EPOCH* | PIPESTATUS | FUNCNAME | DIRSTACK | \
            COMP_* | HISTCMD | PPID | SHLVL | SHELLOPTS | UID | EUID | GROUPS | OPTIND | OPTARG | curPhase | startTime | endTime | phases | runPhase) continue ;;
        esac
        if nfcxxText=$(declare -p "$nfcxxName" 2> /dev/null); then
            [[ ! $nfcxxText =~ ^declare\ -[a-zA-Z]*r ]] || continue
            nfcxxText=${nfcxxText/#declare /declare -g }
        else
            nfcxxText=$(declare -f "$nfcxxName") || continue
        fi
        if [ -z "${nfcxxHasVars-}" ]; then nfcxxHad[$nfcxxName]=$nfcxxText
        elif [ "${nfcxxHad[$nfcxxName]-}" != "$nfcxxText" ]; then printf '%s\n' "$nfcxxText"
        fi
    done
    nfcxxHasVars=1
}

nfcxxSaveTree() {
    local nfcxxOut
    mkdir -p "$tree"
    for nfcxxOut in $(getAllOutputNames); do
        [ "$nfcxxOut" = tree ] || [ ! -e "${!nfcxxOut}" ] || { echo "nfcxx units: \$$nfcxxOut is there before the build, so the package configures again"; return 0; }
    done
    { nfcxxVars; printf 'cd %q\n' "$PWD"; } > "$tree/vars"
    (
        cd "$NIX_BUILD_TOP"
        find . -mindepth 1 -maxdepth 1 ! -name '.nfcxx*' ! -name env-vars ! -name '.attrs.*' -print0 |
            tar --format=posix --sort=name --owner=0 --group=0 --numeric-owner -cf "$tree/tree.tar" --null -T -
    )
}

# in the plan, in place of the build and of all that comes after it
nfcxxPlanPhase() {
    local nfcxxNames=() nfcxxOut
    nfcxxSaveTree
    as -o "$NIX_BUILD_TOP/.nfcxx-empty.o" /dev/null
    (
        export NFCXX_UNIT_MODE=plan NFCXX_UNIT_EMPTY=$NIX_BUILD_TOP/.nfcxx-empty.o
        # a step that runs what is not built fails, and the others go on
        export MAKEFLAGS="k ${MAKEFLAGS-}"
        ninjaFlagsArray+=(-k0)
        runPhase buildPhase
    ) || true
    for nfcxxOut in $nfcxxUnitNames; do nfcxxNames+=("${!nfcxxOut}"); done
    @ruby@ @units@ pack "${nfcxxNames[@]}"
    for nfcxxOut in $(getAllOutputNames); do [ -e "${!nfcxxOut}" ] || mkdir -p "${!nfcxxOut}"; done
    exit 0
}

# in the package, from its build on: what a configure script tries is not planned
nfcxxTakeUnits() { [ -z "${NFCXX_UNITS-}" ] || export NFCXX_UNIT_MODE=take; }
preBuildHooks+=(nfcxxTakeUnits)
nfcxxUnitsReport() { [ "${NFCXX_UNIT_MODE-}" != take ] || @ruby@ @units@ report; }
postBuildHooks+=(nfcxxUnitsReport)
