# $? (the status of the last child process waited for) is nil: a lowered program starts no process, and CRuby's $? is nil
# before the first one.
s = $?
[s, $?.nil?, $?.to_s]
