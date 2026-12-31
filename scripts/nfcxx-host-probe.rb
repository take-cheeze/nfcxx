# The host compiler's probes of a compile, started ahead (tests/driver-host-probe): the driver asks
# scripts/host-sys.rb three questions one after the other (host_dialect, host_sys_includes, host_gnu_version: a run of the
# host compiler each), in the middle of its own start. NfcxxHostProbe.start runs the three at once while the driver loads
# and reads its arguments, and take gives an answer to the caller that would have run the same command in the same
# environment; any other caller gets nil and runs its own. Only the compiled host-sys is started ahead (a process start of
# a millisecond): a compile that asks none of them has then paid for three short processes on other processors.
module NfcxxHostProbe
  COMMANDS = %w[host_dialect host_sys_includes host_gnu_version].freeze

  module_function

  # Starts the probes. CMD: the command of host-sys.rb (NfcxxMrbbc.script_command).
  def start(cmd)
    return if @pending || cmd.length != 1   # (once; and not under CRuby, whose start is most of an answer's time)

    @cmd = cmd
    @env = ENV.to_h
    @pending = {}
    COMMANDS.each { |c| @pending[c] = IO.popen([*cmd, c], err: File::NULL) }
    at_exit { finish }
  rescue SystemCallError
    finish
  end

  # What `CMD COMMAND` printed in the environment ENV_H (a Hash), or nil when that was not started ahead.
  def take(cmd, command, env_h)
    io = @pending && cmd == @cmd && env_h == @env ? @pending.delete(command) : nil
    return nil unless io

    out = io.read
    io.close
    out
  rescue SystemCallError, IOError
    nil
  end

  # The probes nobody took: their processes are waited for.
  def finish
    (@pending || {}).each_value do |io|
      io.close
    rescue SystemCallError, IOError
      nil
    end
    @pending = {}
  end
end
