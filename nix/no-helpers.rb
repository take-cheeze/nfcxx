# scripts/nfcxx-mrbbc.rb of the Nix package nfcxxHost, which has no compiled helpers: every script runs under Ruby. The real file changes with the
# helpers of other targets, and each change would build the packages of nfcxxStdenv again (docs/notes/nix-package.md, "Caching").
module NfcxxMrbbc
  module_function

  ROOT = File.expand_path("..", __dir__)

  class Unavailable < StandardError; end

  # NAME => helper: each is there, for the name of its variable
  Helper = Struct.new(:name, :var)
  HELPERS = Hash.new do |_, name|
    Helper.new(name, name == "nfcxx-pathb" ? "NFCXX_PATHB_PLAN_BACKEND" : "NFCXX_#{name.delete_prefix("nfcxx-").tr("-", "_").upcase}_BACKEND")
  end

  def for_script(_script) = nil
  def script_command(script, ruby, _env = ENV, root: ROOT) = [ruby, File.join(root, "scripts", script)]
  def mrb_exe(_script, _env = ENV) = nil

  # nil: the Ruby. NFCXX_<NAME>_BACKEND=mrbbc asks for what is not here
  def exe(name, env = ENV)
    raise Unavailable, "nfcxx: #{name}: this package has no compiled helpers" if env[HELPERS[name].var] == "mrbbc"
  end
end
