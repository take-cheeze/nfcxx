# Background jobs for the scripts of tests/ast and tests/nfcast-py. `wait PID` is not a way to ask for a finished job's status here: bash forgets it when
# a later child of the shell gets the same process ID ("pid N is not a child of this shell", status 127), which happens on a busy
# machine with 32768 process IDs. Each job leaves a file instead.
#   job OUT COMMAND...    COMMAND in the background, its output in OUT.log; OUT.ok exists once it has succeeded
#   jobs_ok OUT...        waits for every background job; names the OUTs that have no OUT.ok, and fails when there is one
job() { local out=$1; shift; { rm -f "$out.ok"; "$@" > "$out.log" 2>&1 && : > "$out.ok"; } & }
jobs_ok() {
  local out st=0
  wait
  for out in "$@"; do [ -e "$out.ok" ] || { echo "failed: $(basename "$out")"; st=1; }; done
  return $st
}
