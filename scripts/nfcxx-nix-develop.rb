# "nfcxx nix develop", "print-dev-env" and "nix-shell" (docs/notes/nix.md): the environment that a derivation's builder would have, for an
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

  # ARGS: drv, profile (whether to keep the environment in one), json, command (or nil), hostBash (or ""),
  # phase (or ""), redirects (name, path and dir of each), nixShell (nil, or pure, interactive, command (or nil), shell (or ""))
  def initialize(host, args)
    @host = host
    @args = args
    @old = args["nixShell"]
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
    last = script_end
    if last
      out.write(remove + script + last)
      out.close
      return { "command" => [@old && !@old["shell"].empty? ? @old["shell"] : @bash, file], "env" => {} }
    end
    # the interactive shell is the host's bash when there is one: stdenv's has no line editing
    bash = @args["hostBash"].empty? ? @bash : @args["hostBash"]
    bash = @old["shell"] if @old && !@old["shell"].empty?
    start = @old && @old["pure"] ? "" : "[ -n \"$PS1\" ] && [ -e ~/.bashrc ] && source ~/.bashrc\n"
    out.write(start + remove + script + "SHELL=#{NixUtil.shell_quote(bash)}\n" + (@old ? prompt : settings_prompt))
    out.close
    { "command" => [bash, "--rcfile", file], "env" => { "SHELL" => bash } }
  end

  private

  # the last lines of the script that a shell runs which is not interactive, nil for one that is
  def script_end
    if @old
      return nil if @old["interactive"]
      return @old["command"] ? @old["command"] + "\n" : "exit 0\n"
    end
    if @args["command"]
      words = @args["command"].map { |word| NixUtil.shell_quote(word) }
      return "exec " + words.join(" ") + "\n"
    end
    return nil if @args["phase"].empty?
    phase = @args["phase"] + "Phase"
    # stdenv's runHook does nothing for a name that it does not know; the exit code is not the phase's, as in Nix
    "if ! type runHook >/dev/null 2>&1; then echo 'error: this environment has no phases: it has no runHook' >&2; exit 1; fi\n" \
      "if ! type #{phase} >/dev/null 2>&1 && [ -z \"${#{phase}-}${#{phase}Hooks-}\" ]; then\n" \
      "echo \"error: this environment has no phase '#{@args["phase"]}'\" >&2; exit 1; fi\n" \
      "foundMakefile=1\nrunHook #{phase}\nexit 0\n"
  end

  # nix-shell's, and its --command: that ends the shell unless it returns
  # bash-prompt, bash-prompt-prefix and bash-prompt-suffix, also of the flake itself
  def settings_prompt
    set = "[ -n \"$PS1\" ] && "
    text = @args["prompt"].nil? ? "" : set + "PS1=#{NixUtil.shell_quote(@args["prompt"])}\n"
    text += set + "PS1=#{NixUtil.shell_quote(@args["promptPrefix"])}\"$PS1\"\n" unless @args["promptPrefix"].empty?
    text += set + "PS1+=#{NixUtil.shell_quote(@args["promptSuffix"])}\n" unless @args["promptSuffix"].empty?
    text
  end

  def prompt
    text = "[ -n \"${NIX_SHELL_PRESERVE_PROMPT-}\" ] || PS1='\\n\\[\\e[1;32m\\][nix-shell:\\w]\\$\\[\\e[0m\\] '\n"
    @old["command"] ? text + @old["command"] + "\nexit\n" : text
  end

  def build
    drv = @host.ask("derivation", { "path" => @args["drv"] })
    @bash = drv["builder"]
    unless File.basename(@bash) == "bash"
      return without_builder(drv) if @old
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
    like_nix_shell(drv) if @old
    @host.ask("addToProfile", { "path" => path }) if @args["profile"]
  end

  # nix-shell takes any builder: the shell then has just what the derivation says
  def without_builder(drv)
    @bash = @args["hostBash"]
    raise NixError, "'nix-shell' needs a 'bash' in PATH for a derivation whose builder is not one" if @bash.empty?
    values = @host.ask("buildInputs", { "path" => @args["drv"] })
    variables = { "IN_NIX_SHELL" => { "type" => "exported", "value" => "" }, "NIX_STORE" => { "type" => "exported", "value" => "/nix/store" } }
    values.keys.sort.each { |key| variables[key] = { "type" => "exported", "value" => values[key] } }
    @env = { "variables" => variables, "bashFunctions" => {} }
    @outputs = {}
    like_nix_shell(drv)
  end

  # nix-shell's environment has the derivation's own name and outputs
  def like_nix_shell(drv)
    variables = @env["variables"]
    variables["name"]["value"] = drv["name"] if variables["name"]
    variables["IN_NIX_SHELL"]["value"] = @old["pure"] ? "pure" : "impure"
    @own = drv["outputs"]
  end

  # a mutable directory in place of each path of --redirect
  def redirect(text)
    @args["redirects"].each do |entry|
      from = entry["path"]
      if text.include?(from)
        raise NixError, "cannot redirect to '#{entry["dir"]}': the name has a quote" if entry["dir"].include?("'")
        NixUtil.log("redirecting '#{from}' to '#{entry["dir"]}'")
        text = text.gsub(from) { entry["dir"] }
      else
        NixUtil.warning("'#{entry["name"]}' (path '#{from}') is not used by this build environment")
      end
    end
    text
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
    parts << "PATH=\n" if @old && @old["pure"]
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
    text = redirect(parts.join)
    # what a build phase installs goes to ./outputs
    @outputs.keys.sort.each { |name| text = text.gsub(@outputs[name]) { @own ? @own[name] : "#{Dir.pwd}/outputs/#{name}" } }
    # the hook is the last thing: it may replace the shell
    text + "eval \"${shellHook:-}\"\n"
  end
end
