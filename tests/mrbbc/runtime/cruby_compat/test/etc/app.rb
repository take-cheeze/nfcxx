# etc's C extension (etc 1.4.6, unmodified) under CRuby and lowered: what the AR boot's gems use of it (concurrent-ruby's
# Etc.nprocessors, tmpdir's Etc.systmpdir) and the passwd and group lookups
require 'etc'

def show(label)
  value = yield
  puts "#{label}: #{value.is_a?(String) ? value.b.inspect : value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}"
end

show('version') { Etc::VERSION }
show('nprocessors') { n = Etc.nprocessors; [n.class, n > 0] }
show('systmpdir') { Etc.systmpdir }
show('sysconfdir') { Etc.sysconfdir }
show('uname') { [Etc.uname[:sysname], Etc.uname.size] }
show('getpwuid 0') { pw = Etc.getpwuid(0); [pw.name, pw.uid, pw.gid, pw.dir] }
show('getpwnam root') { Etc.getpwnam('root').uid }
show('getpwnam none') { Etc.getpwnam('no-such-user-x') }
show('getgrgid 0') { gr = Etc.getgrgid(0); [gr.name, gr.gid] }
show('getgrnam root') { Etc.getgrnam('root').gid }
show('sysconf') { [Etc.sysconf(Etc::SC_PAGESIZE) > 0, Etc.sysconf(Etc::SC_NPROCESSORS_ONLN) > 0] }
show('confstr') { Etc.confstr(Etc::CS_PATH).class }
show('passwd struct') { Etc::Passwd.members.first(3) }
show('getlogin class') { [String, NilClass].include?(Etc.getlogin.class) }
