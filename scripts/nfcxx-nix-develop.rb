# "nfcxx nix develop" and "print-dev-env" (docs/notes/nix.md): the environment that a derivation's builder would have, for an
# interactive shell. A copy of the derivation runs scripts/nfcxx-nix-develop-env.bash in place of its builder's script.
require "json"
require_relative "nfcxx-nix-host"

class NixDevelop
  # what the shell keeps of its own
  IGNORED = %w[BASHOPTS HOME HOSTNAME NIX_BUILD_TOP NIX_ENFORCE_PURITY NIX_LOG_FD NIX_REMOTE PPID SHELL SHELLOPTS SHLVL
               SSL_CERT_FILE NIX_SSL_CERT_FILE TEMP TEMPDIR TERM TMP TMPDIR TZ UID EUID PWD OLDPWD NIX_ATTRS_JSON_FILE
               NIX_ATTRS_SH_FILE].freeze
  # the environment's come before the shell's own
  JOINED = %w[PATH XDG_DATA_DIRS].freeze
  # the environment is not the package: what is said of the package's outputs does not hold for it
  CHECKS = %w[allowedReferences allowedRequisites disallowedReferences disallowedRequisites].freeze
  FIXED = %w[outputHash outputHashAlgo outputHashMode].freeze

  # ARGS: drv, profile (a link to keep the environment with, or ""), json, command (or nil), hostBash (or "")
  def initialize(host, args)
    @host = host
    @args = args
    build
  end

  def print
    $stdout.write(@args["json"] ? NixUtil.pretty(@env) + "\n" : script)
    nil
  end

  # the shell to become: its command and what it has in its environment besides
  def shell
    file = nil
    number = 0
    begin
      file = "/nix/var/nix/tmp/rc.#{Process.pid}.#{number}"
      out = File.open(file, File::WRONLY | File::CREAT | File::EXCL, 0o600)
    rescue Errno::EEXIST
      number += 1
      retry
    end
    remove = "rm -f #{NixUtil.shell_quote(file)}\n"
    if @args["command"]
      words = @args["command"].map { |word| NixUtil.shell_quote(word) }
      out.write(script + remove + "exec " + words.join(" ") + "\n")
      out.close
      return { "command" => [@bash, file], "env" => {} }
    end
    # the interactive shell is the host's bash when there is one: stdenv's has no line editing
    bash = @args["hostBash"].empty? ? @bash : @args["hostBash"]
    out.write("[ -n \"$PS1\" ] && [ -e ~/.bashrc ] && source ~/.bashrc\n" + remove + script +
              "SHELL=#{NixUtil.shell_quote(bash)}\n")
    out.close
    { "command" => [bash, "--rcfile", file], "env" => { "SHELL" => bash } }
  end

  private

  def build
    drv = @host.ask("derivation", { "path" => @args["drv"] })
    @bash = drv["builder"]
    unless File.basename(@bash) == "bash"
      raise NixError, "'nix develop' only works on derivations that use 'bash' as their builder"
    end
    name = drv["name"] + "-env"
    set = {}
    set["name"] = name if drv["env"].include?("name")
    if drv["json"]
      json = JSON.parse(drv["json"])
      json["name"] = name
      json.delete("outputChecks")
      FIXED.each { |key| json.delete(key) }
      set["__json"] = JSON.generate(NixUtil.sorted(json))
    end
    text = File.read("#{@host.info["scripts"]}/nfcxx-nix-develop-env.bash")
    @outputs = @host.ask("buildCopy", { "path" => @args["drv"], "name" => name, "script" => text, "set" => set,
                                        "unset" => CHECKS + FIXED })
    # one output has the environment, the others are empty
    path = @outputs.keys.sort.map { |key| @outputs[key] }.find { |output| File.file?(output) && File.size(output) > 0 }
    raise NixError, "the environment of '#{@args["drv"]}' is empty" if path.nil?
    text = File.binread(path)
    # a variable may hold any bytes, JSON only UTF-8: then each byte goes through as the character with its number
    @env = text.dup.force_encoding("UTF-8").valid_encoding? ? JSON.parse(text.force_encoding("UTF-8")) : narrow(JSON.parse(text.bytes.pack("U*")))
    @host.ask("addRoot", { "link" => @args["profile"], "path" => path }) unless @args["profile"].empty?
  end

  def narrow(value)
    case value
    when Hash
      result = {}
      value.each { |key, item| result[narrow(key)] = narrow(item) }
      result
    when Array then value.map { |item| narrow(item) }
    when String then value.codepoints.pack("C*").force_encoding("UTF-8")
    else value
    end
  end

  def variable(name, entry)
    value = entry["value"]
    case entry["type"]
    when "array"
      "declare -a #{name}=(#{value.map { |item| NixUtil.shell_quote(item) + " " }.join})\n"
    when "associative"
      items = value.keys.sort.map { |key| "[#{NixUtil.shell_quote(key)}]=#{NixUtil.shell_quote(value[key])} " }
      "declare -A #{name}=(#{items.join})\n"
    when "exported" then "#{name}=#{NixUtil.shell_quote(value)}\nexport #{name}\n"
    else "#{name}=#{NixUtil.shell_quote(value)}\n"
    end
  end

  # what a shell sources
  def script
    parts = ["unset shellHook\n"]
    JOINED.each { |name| parts << "#{name}=${#{name}:-}\nnfcxx_saved_#{name}=\"$#{name}\"\n" }
    variables = @env["variables"]
    variables.keys.sort.each { |name| parts << variable(name, variables[name]) unless IGNORED.include?(name) }
    functions = @env["bashFunctions"]
    functions.keys.sort.each { |name| parts << "#{name} ()\n{#{functions[name]}}\n" }
    JOINED.each { |name| parts << "#{name}=\"$#{name}${nfcxx_saved_#{name}:+:$nfcxx_saved_#{name}}\"\n" }
    parts << "export NIX_BUILD_TOP=\"$(mktemp -d -t nix-shell.XXXXXX)\"\n"
    %w[TMP TMPDIR TEMP TEMPDIR].each { |name| parts << "export #{name}=\"$NIX_BUILD_TOP\"\n" }
    files = @env["structuredAttrs"]
    if files
      files.keys.sort.each { |name| parts << "printf %s #{NixUtil.shell_quote(files[name])} > \"$NIX_BUILD_TOP/#{name}\"\n" }
      parts << "export NIX_ATTRS_JSON_FILE=\"$NIX_BUILD_TOP/.attrs.json\" NIX_ATTRS_SH_FILE=\"$NIX_BUILD_TOP/.attrs.sh\"\n"
    end
    text = parts.join
    # what a build phase installs goes to ./outputs
    @outputs.keys.sort.each { |name| text = text.gsub(@outputs[name]) { "#{Dir.pwd}/outputs/#{name}" } }
    # the hook is the last thing: it may replace the shell
    text + "eval \"${shellHook:-}\"\n"
  end
end
