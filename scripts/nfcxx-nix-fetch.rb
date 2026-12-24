# Fetches what flake references name (docs/notes/nix.md, "Flakes"): registries, forges, tarballs, Git repositories and paths. A
# part of scripts/nfcxx-nix-helper.rb. nfcnix does the transfers, the unpacking, the hashing and the store, and runs Git outside
# the namespace (tools/nix/fetch.cpp has the requests).
require "json"
require_relative "nfcxx-nix-host"
require_relative "nfcxx-nix-ref"
require_relative "nfcxx-nix-git"

# a tree or file in the store; LOCKED: the attributes that name exactly this content; INFO: more for sourceInfo (dirtyRev)
class NixFetched
  attr_reader :path, :locked, :info

  def initialize(path, locked, info = {})
    @path = path
    @locked = locked
    @info = info
  end

  def to_h = { "path" => @path, "locked" => @locked, "info" => @info }
end

class NixFetcher
  def initialize(host)
    @host = host
    @registries = nil
  end

  # --- registries ---

  # INPUT with an indirect reference looked up
  def resolve(input)
    from = input
    count = 0
    while input["type"] == "indirect"
      count += 1
      raise NixError, "cycle detected in flake registry for '#{NixRef.show(from)}'" if count > 100
      found = nil
      registries.each { |registry| found ||= lookup(registry["flakes"] || [], input) }
      raise NixError, "cannot find flake '#{NixRef.show(input)}' in the flake registries" unless found
      input = found
    end
    input
  end

  # --- one input ---

  # QUIET: no warning about uncommitted changes. VERIFY: a commit that has to be signed is looked at even when its tree is here.
  def fetch(input, quiet = false, verify = false)
    input = resolve(input)
    wanted = input["narHash"]
    if wanted && !(verify && NixGit.verify?(input))   # the content is known: it may be here already
      path = @host.ask("sourceWithHash", { "narHash" => wanted })
      return NixFetched.new(path, input) if path
    end
    type = input["type"] || ""
    fetched =
      case type
      when "github", "gitlab", "sourcehut" then forge(input)
      when "tarball", "file" then download(input)
      when "git"
        found = (@git ||= NixGit.new(@host, self)).fetch(input, quiet)
        NixFetched.new(found["path"], found["locked"], found["info"])
      when "path" then path(input)
      when "mercurial", "hg" then raise NixError, "Mercurial inputs are not supported"
      else raise NixError, "input type '#{type}' is not supported"
      end
    if wanted && fetched.locked["narHash"] != wanted
      raise NixError, "NAR hash mismatch in input '#{NixRef.show(input)}', expected '#{wanted}' but got '#{fetched.locked["narHash"]}'"
    end
    fetched.locked["dir"] = input["dir"] if input["dir"] && !input["dir"].empty?
    fetched
  end

  # runs a program outside of the namespace; its status, out and err. FILE takes the output in place of out; INPUT is the text,
  # and INPUT_FILE the file, that it reads.
  def try(argv, cwd: "", env: {}, file: "", input: "", input_file: "")
    @host.ask("run", { "argv" => argv, "cwd" => cwd, "env" => env, "file" => file, "input" => input, "inputFile" => input_file,
                       "try" => true })
  end

  # its output; an error when it fails
  def run(argv, cwd: "", env: {}, file: "", input_file: "")
    @host.ask("run", { "argv" => argv, "cwd" => cwd, "env" => env, "file" => file, "input" => "", "inputFile" => input_file,
                       "try" => false })["out"]
  end

  # a path as programs outside of the namespace see it
  def outside(path)
    path == "/nix" || path.start_with?("/nix/") ? @host.info["store"] + path : path
  end

  # --- what mutable references pointed to, for an hour as in Nix (tarball-ttl); FOREVER: what cannot change ---

  def cached(key, forever = false) = @host.ask("cached", { "key" => key, "forever" => forever })

  def remember(key, value) = @host.ask("remember", { "key" => key, "value" => value })

  def remembered(key)
    value = cached(key)
    if value.nil?
      value = yield
      remember(key, value)
    end
    value
  end

  def cached_tree(key, forever)
    entry = cached(key, forever)
    entry && valid?(entry["path"]) ? NixFetched.new(entry["path"], entry["locked"]) : nil
  end

  def remember_tree(key, fetched) = remember(key, { "path" => fetched.path, "locked" => fetched.locked })

  # --- the store ---

  def valid?(path) = @host.ask("valid", { "path" => path })

  # adds a tree or file: its store path
  def add(path) = @host.ask("addSource", { "path" => path })

  def nar_hash(path) = @host.ask("narHash", { "path" => path })

  def with_tmp
    tmp = @host.ask("makeTmp")
    begin
      yield tmp
    ensure
      @host.ask("removeTmp", { "path" => tmp })
    end
  end

  private

  def lookup(entries, input)
    entries.each do |entry|
      from = entry["from"]
      to = entry["to"]
      next unless from && to && from["id"] == input["id"]
      exact = from["ref"] || from["rev"]
      next if exact && (from["ref"] != input["ref"] || from["rev"] != input["rev"])
      result = to.dup
      unless exact
        if input["ref"]
          result["ref"] = input["ref"]
          result.delete("rev")
        end
        if input["rev"]
          result["rev"] = input["rev"]
          result.delete("ref") unless result["type"] == "git"
        end
      end
      result["dir"] = input["dir"] if input["dir"]
      return result
    end
    nil
  end

  def registries
    return @registries if @registries
    result = []
    config = ENV["XDG_CONFIG_HOME"] || ""
    config = "#{ENV["HOME"]}/.config" if config.empty?
    ["#{config}/nix/registry.json", "/etc/nix/registry.json"].each do |file|
      result << JSON.parse(File.read(file)) if NixUtil.exists?(file)
    end
    url = @host.ask("registry")
    if url.start_with?("/") then result << JSON.parse(File.read(url))
    elsif !url.empty?
      result << remembered("registry:" + url) do
        with_tmp do |tmp|
          @host.ask("download", { "url" => url, "dest" => "#{tmp}/r" })
          JSON.parse(File.read("#{tmp}/r"))
        end
      end
    end
    @registries = result
  end

  # --- the types ---

  def forge_url(input, which)
    owner = NixRef.need(input, "owner")
    repo = NixRef.need(input, "repo")
    case input["type"]
    when "github"
      # codeload answers both what a branch points to and what it holds, without a rate limit
      host = input["host"] || "github.com"
      return "https://codeload.github.com/#{owner}/#{repo}/tar.gz/#{NixUtil.percent_encode(which, "/")}" if host == "github.com"
      "https://#{host}/#{owner}/#{repo}/archive/#{NixUtil.percent_encode(which, "/")}.tar.gz"
    when "gitlab"
      "https://#{input["host"] || "gitlab.com"}/api/v4/projects/#{NixUtil.percent_encode(owner)}%2F#{NixUtil.percent_encode(repo)}" \
        "/repository/archive.tar.gz?sha=#{NixUtil.percent_encode(which)}"
    else "https://#{input["host"] || "git.sr.ht"}/#{owner}/#{repo}/archive/#{NixUtil.percent_encode(which, "/")}.tar.gz"
    end
  end

  def forge(input)
    rev = input["rev"]
    url = forge_url(input, rev || input["ref"] || "HEAD")
    known = cached_tree("forge:" + url, !rev.nil?)
    return known if known
    NixUtil.log("fetching '#{NixRef.show(input)}'...")
    with_tmp do |tmp|
      archive = "#{tmp}/a.tar.gz"
      @host.ask("download", { "url" => url, "dest" => archive })
      commit = @host.ask("archiveCommit", { "file" => archive })
      rev ||= commit
      raise NixError, "cannot tell the commit of '#{NixRef.show(input)}' from its archive" unless NixRef.rev?(rev)
      raise NixError, "the archive of '#{NixRef.show(input)}' holds commit #{commit}" unless commit.empty? || commit == rev
      tree = @host.ask("unpack", { "file" => archive, "dir" => "#{tmp}/x" })
      path = add(tree["top"])
      locked = {}
      %w[type owner repo host].each { |key| locked[key] = input[key] if input[key] }
      locked["rev"] = rev
      locked["lastModified"] = tree["lastModified"]
      locked["narHash"] = nar_hash(path)
      fetched = NixFetched.new(path, locked)
      remember_tree("forge:" + url, fetched)
      remember_tree("forge:" + forge_url(input, rev), fetched) unless input["rev"]   # the commit itself is now known too
      fetched
    end
  end

  def download(input)
    url = NixRef.need(input, "url")
    key = "#{input["type"]}:#{url}"
    known = cached_tree(key, false)
    return known if known
    NixUtil.log("downloading '#{url}'...")
    with_tmp do |tmp|
      immutable = @host.ask("download", { "url" => url, "dest" => "#{tmp}/a" })
      locked = input.dup
      locked.delete("dir")
      if input["type"] == "file" then path = add("#{tmp}/a")
      else
        tree = @host.ask("unpack", { "file" => "#{tmp}/a", "dir" => "#{tmp}/x" })
        path = add(tree["top"])
        if immutable   # the server says which URL always has this content
          locked = NixRef.parse("tarball+" + immutable, "", false)
          if input["rev"] && locked["rev"] && locked["rev"] != input["rev"]
            raise NixError, "'#{url}' now serves revision #{locked["rev"]}"
          end
        end
        locked["lastModified"] = tree["lastModified"] unless locked["lastModified"]
      end
      locked["narHash"] = nar_hash(path)
      fetched = NixFetched.new(path, locked)
      remember_tree(key, fetched)
      fetched
    end
  end

  def path(input)
    path = NixRef.need(input, "path")
    unless path.start_with?("/")
      raise NixError, "cannot fetch input '#{NixRef.show(input)}' because it uses a relative path"
    end
    path = NixUtil.canon_path(path)
    tree = path
    unless valid?(path)   # already a tree in the store
      raise NixError, "path '#{path}' does not exist or is not a directory" unless File.directory?(path)
      tree = add(path)
    end
    locked = input.dup
    locked["narHash"] = nar_hash(tree)
    locked["lastModified"] = @host.ask("newest", { "path" => path }) unless locked["lastModified"]
    NixFetched.new(tree, locked)
  end
end
