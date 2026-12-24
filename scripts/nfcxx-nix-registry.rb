# Flake registries (docs/notes/nix.md, "Registries"): what a name such as "nixpkgs" stands for, and "nix registry". A part of
# scripts/nfcxx-nix-helper.rb.
require "json"
require "fileutils"
require_relative "nfcxx-nix-host"
require_relative "nfcxx-nix-ref"

class NixRegistries
  SYSTEM = "/etc/nix/registry.json"

  def initialize(host, fetcher)
    @host = host
    @fetcher = fetcher
    @flags = []   # of --override-flake and --inputs-from
    @read = {}
  end

  def override(from, to)
    @flags << { "from" => from, "to" => to }
    nil
  end

  # INPUT, when it is a name, looked up until nothing matches. LIMITED: for a flake.nix, which the user's and the system's own
  # registries say nothing about: it would mean something else on another computer.
  def resolve(input, limited = false) = input["type"] == "indirect" ? lookup(input, limited) : input

  # {"args" => [SUBCOMMAND, ...], "file" => a registry in place of the user's, or ""}
  def command(call)
    sub = call["args"][0]
    args = call["args"][1..] || []
    file = call["file"]
    raise NixError, "'nix registry #{sub}' does not take '--registry'" if !file.empty? && !%w[add remove pin].include?(sub)
    file = user_file if file.empty?
    case sub
    when "list"
      arity(sub, args, 0, 0)
      list
    when "resolve" then args.each { |ref| puts NixRef.show(lookup(parse(ref), false)) }
    when "add"
      arity(sub, args, 2, 2)
      change(file, parse(args[0]), parse(args[1]))
    when "remove"
      arity(sub, args, 1, 1)
      change(file, parse(args[0]), nil)
    when "pin"
      arity(sub, args, 1, 2)
      from = parse(args[0])
      change(file, from, pinned(parse(args[-1])))
    else raise NixError, "'nix registry' needs a subcommand: list, add, remove, pin or resolve"
    end
    nil
  end

  private

  def arity(sub, args, least, most)
    raise NixError, "'nix registry #{sub}' needs more arguments" if args.size < least
    raise NixError, "unexpected argument '#{args[most]}'" if args.size > most
  end

  # a reference to keep: a relative path would mean another folder each time
  def parse(ref)
    input = ref.start_with?(".") ? nil : NixRef.parse(ref, ref.start_with?("/") ? "/" : "", false)
    unless input && (input["type"] != "path" || input["path"].start_with?("/"))
      raise NixError, "flake reference '#{ref}' is not an absolute path"
    end
    input
  end

  def user_file
    config = ENV["XDG_CONFIG_HOME"] || ""
    config = "#{ENV["HOME"]}/.config" if config.empty?
    "#{config}/nix/registry.json"
  end

  def same(input)
    input = input.dup
    input.delete("dir")
    input
  end

  def match?(entry, input)
    from = same(entry["from"])
    input = same(input)
    return true if from == input
    return false if entry["exact"]
    input.delete("ref")
    input.delete("rev")
    from == input
  end

  # what ENTRY makes of INPUT: its "to", with the branch and commit that INPUT asks for
  def apply(entry, input)
    to = entry["to"].dup
    to.delete("__final")
    to["dir"] = input["dir"] if input["dir"] && !to["dir"]
    asked = {}
    %w[ref rev].each { |key| asked[key] = input[key] if input[key] && !entry["from"][key] }
    return to if asked.empty?
    type = to["type"]
    unless type == "indirect" || type == "git" || NixRef::FORGES.include?(type)
      what = asked["ref"] ? "branch/tag name" : "revision"
      raise NixError, "don't know how to set #{what} of input '#{NixRef.show(to)}' to '#{asked["ref"] || asked["rev"]}'"
    end
    if NixRef::FORGES.include?(type)
      if asked.size == 2
        raise NixError, "cannot apply both a commit hash (#{asked["rev"]}) and a branch/tag name ('#{asked["ref"]}') to input '#{NixRef.show(to)}'"
      end
      %w[ref rev].each { |key| to.delete(key) }
    end
    %w[narHash lastModified revCount].each { |key| to.delete(key) }   # they say what it was
    asked.each { |key, value| to[key] = value }
    to
  end

  def lookup(input, limited)
    from = input
    count = 0
    loop do
      indirect = input["type"] == "indirect"
      if indirect && !@host.ask("registry")["use"]
        raise NixError, "'#{NixRef.show(input)}' is an indirect flake reference, but registry lookups are not allowed"
      end
      entry = nil
      (limited ? %w[flags global] : %w[flags user system global]).each do |name|
        entry ||= entries(name, !indirect).find { |one| match?(one, input) }
      end
      unless entry
        raise NixError, "cannot find flake '#{NixRef.show(input)}' in the flake registries" if indirect
        return input
      end
      count += 1
      raise NixError, "cycle detected in flake registry for '#{NixRef.show(from)}'" if count > 100
      input = apply(entry, input)
    end
  end

  # OPTIONAL: what is looked up is no name, so it is usable without the global registry
  def entries(name, optional = false)
    return @flags if name == "flags"
    @read[name] ||=
      case name
      when "user" then usable(user_file)
      when "system" then usable(SYSTEM)
      else global(optional)
      end
  end

  def global(optional)
    url = @host.ask("registry")["url"]
    return [] if url.empty?
    return usable(url) if url.start_with?("/")
    data = @fetcher.remembered("registry:" + url) do
      @fetcher.with_tmp do |tmp|
        @host.ask("download", { "url" => url, "dest" => "#{tmp}/r" })
        JSON.parse(File.read("#{tmp}/r"))
      end
    end
    check(data, url)
  rescue HostFailure => e
    raise e unless optional
    NixUtil.warning("cannot download the flake registry '#{url}'")
    []
  end

  def read(file)
    return [] unless NixUtil.exists?(file)
    begin
      data = JSON.parse(File.read(file))
    rescue JSON::JSONError => e
      raise NixError, "cannot parse flake registry '#{file}': #{e.message.strip}"
    end
    check(data, file)
  end

  def check(data, file)
    version = data.is_a?(Hash) ? data["version"] : nil
    raise NixError, "flake registry '#{file}' has unsupported version #{version || "(none)"}" unless version == 2
    list = data["flakes"] || []
    unless list.is_a?(Array) && list.all? { |one| one.is_a?(Hash) && one["from"].is_a?(Hash) && one["to"].is_a?(Hash) }
      raise NixError, "flake registry '#{file}' has an entry without 'from' and 'to'"
    end
    list
  end

  # a broken file does not stop what may not need it
  def usable(file)
    read(file)
  rescue NixError => e
    NixUtil.warning(e.message)
    []
  end

  def list
    %w[flags user system global].each do |name|
      entries(name).each do |entry|
        to = entry["to"].dup
        to.delete("__final")
        puts format("%-6s %s %s", name, NixRef.show(entry["from"]), NixRef.show(to))
      end
    end
  end

  # The registry FILE without entries for FROM and, unless TO is nil, with one that says TO. Not for a file that cannot be read,
  # whose other entries would be lost.
  def change(file, from, to)
    from = same(from)
    list = read(file).reject { |entry| same(entry["from"]) == from }
    list << { "from" => from, "to" => to } if to
    FileUtils.mkdir_p(File.dirname(file))
    NixUtil.write_whole(file, NixUtil.pretty({ "flakes" => list, "version" => 2 }))
  end

  # what INPUT is now, with the attributes that Nix writes for it
  def pinned(input)
    input = lookup(input, false)
    locked = @fetcher.fetch(input).locked.dup
    type = locked["type"]
    locked.delete("narHash") unless type == "tarball" || type == "file"
    NixUtil.warning("flake '#{NixRef.show(locked)}' is not locked") unless locked["rev"] || locked["narHash"]
    locked["__final"] = true
    locked["dir"] = input["dir"] if input["dir"]
    locked
  end
end
