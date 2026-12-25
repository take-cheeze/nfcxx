# landlock's extension (unmodified; not its Ruby part), under CRuby and lowered: its constants and the calls that change nothing
module Landlock
  class Error < StandardError; end
  class SyscallError < Error; end
  class UnsupportedError < Error; end
end
require 'landlock'
p Landlock::ACCESS_FS_EXECUTE, Landlock::ACCESS_FS_READ_DIR, Landlock::ACCESS_NET_BIND_TCP, Landlock::SCOPE_SIGNAL
p Landlock.abi_version.is_a?(Integer)
begin
  Landlock.__send__(:_add_path_rule, -1, '/', 1)
rescue StandardError => e
  p e.is_a?(Landlock::Error)
end
