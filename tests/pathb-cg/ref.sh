# Sourced by run.sh and cross.sh. What a random program has to print: the C++ that il-c.rb makes of its IL, run on this machine.
reference() { # PREFIX [TARGET]: what PREFIX.il does (with PREFIX.c, when there is one) goes to PREFIX.ro, with the status
  local p=$1 flags pie= c=
  flags=$(ruby tests/pathb-cg/il-c.rb --flags ${2-}) || return
  case $flags in *-no-pie*) pie=-no-pie ;; esac
  ruby tests/pathb-cg/il-c.rb "$p.il" > "$p.r.cpp" && ${HOST_CXX:-c++} $flags -c -o "$p.r.o" "$p.r.cpp" || return
  if [ -e "$p.c" ]; then c=$p.r.c.o; ${HOST_CC:-cc} -w -c -o "$c" "$p.c" || return; fi
  ${HOST_CXX:-c++} $pie -o "$p.r" "$p.r.o" $c || return
  timeout 60 "$p.r" > "$p.ro" 2> /dev/null; echo "status $?" >> "$p.ro"
}
export -f reference
