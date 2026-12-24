# Fetches what flake references name (docs/notes/nix.md, "Flakes"): forges, tarballs, Git repositories and paths. A part of
# scripts/nfcxx-nix-helper.rb. nfcnix does the transfers, the unpacking, the hashing and the store, and runs Git outside
# the namespace (tools/nix/fetch.cpp has the requests).
require "json"
require_relative "nfcxx-nix-host"
require_relative "nfcxx-nix-ref"
require_relative "nfcxx-nix-git"
require_relative "nfcxx-nix-hg"
require_relative "nfcxx-nix-registry"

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
  attr_reader :registries

  def initialize(host)
    @host = host
    @registries = NixRegistries.new(host, self)
  end

  # through the registries (scripts/nfcxx-nix-registry.rb); LIMITED: for a flake.nix
  def resolve(input, limited = false) = @registries.resolve(input, limited)

  # --- one input ---

  # QUIET: no warning about uncommitted changes. VERIFY: a commit that has to be signed is looked at even when its tree is here.
  # LIMITED: for resolve().
  def fetch(input, quiet = false, verify = false, limited = false)
    input = resolve(input, limited)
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
      when "hg"
        found = (@hg ||= NixHg.new(@host, self)).fetch(input, quiet)
        NixFetched.new(found["path"], found["locked"], found["info"])
      else raise NixError, "input type '#{type}' is not supported"
      end
    if wanted && fetched.locked["narHash"] != wanted
      raise NixError, "NAR hash mismatch in input '#{NixRef.show(input)}', expected '#{wanted}' but got '#{fetched.locked["narHash"]}'"
    end
    fetched.locked["dir"] = input["dir"] if input["dir"] && !input["dir"].empty?
    fetched
  end

  def git_changes(input) = (@git ||= NixGit.new(@host, self)).changes(input)

  # for a new lock file in a Mercurial repository
  def hg_add(repo, name, message) = (@hg ||= NixHg.new(@host, self)).add(repo, name, message)

  # Starts the downloads that fetch() will do for INPUTS. What cannot be known yet is left to fetch(), which also has the errors.
  def early(inputs)
    downloads = inputs.map { |input| early_request(input) }.compact
    @host.ask("early", { "downloads" => downloads }) if downloads.size > 1
    nil
  end

  # the repository of a flake as a clone for work in it, or the files of what is no repository, in the folder DEST
  def clone_flake(input, dest)
    input = resolve(input)
    if NixUtil.exists?(dest) && !(File.directory?(dest) && Dir.children(dest).empty?)
      raise NixError, "destination path '#{dest}' already exists and is not an empty directory"
    end
    type = input["type"]
    unless type == "git" || NixRef::FORGES.include?(type)
      from = fetch(input).path
      raise NixError, "'#{NixRef.show(input)}' is not a directory" unless File.directory?(from)
      @host.ask("copyTree", { "from" => from, "to" => dest })
      return nil
    end
    raise NixError, "cloning a specific revision is not implemented" if input["rev"]
    url = input["url"]
    if type == "git" then url = NixUtil.percent_decode(url.delete_prefix("file://")) if url.start_with?("file://")
    else
      url = "https://#{forge_host(input)}/#{NixRef.need(input, "owner")}/#{NixRef.need(input, "repo")}#{type == "sourcehut" ? "" : ".git"}"
    end
    argv = ["git", "clone"]
    argv += ["--branch", input["ref"].delete_prefix("refs/heads/").delete_prefix("refs/tags/")] if input["ref"]
    NixUtil.log("cloning '#{url}' into '#{dest}'...")
    run(argv + ["--", url, dest])
    nil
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

  def early_request(input)
    if NixRef::FORGES.include?(input["type"])
      request = forge_request(input, input["rev"] || input["ref"] || "HEAD")
      known = cached_tree("forge:" + request["url"], !input["rev"].nil?)
    elsif input["type"] == "tarball" || input["type"] == "file"
      request = { "url" => NixRef.need(input, "url") }
      known = cached_tree("#{input["type"]}:#{input["url"]}", false)
    end
    known ? nil : request
  rescue NixError
    nil
  end

  # --- the types ---

  HOSTS = { "github" => "github.com", "gitlab" => "gitlab.com", "sourcehut" => "git.sr.ht" }.freeze

  def forge_host(input)
    host = input["host"] || HOSTS[input["type"]]
    raise NixError, "invalid host '#{host}' in '#{NixRef.show(input)}'" unless host.match?(/\A[A-Za-z0-9.-]+(?::[0-9]+)?\z/)
    host
  end

  # the download of the archive of a branch or commit. Its type and scope find the access token, which only nfcnix sees.
  def forge_request(input, which)
    request = { "type" => input["type"], "scope" => "#{forge_host(input)}/#{NixRef.need(input, "owner")}/#{NixRef.need(input, "repo")}" }
    request["url"] = forge_url(input, which, input["type"] == "github" && @host.ask("hasToken", request))
    request
  end

  # TOKEN: from the API, which is what takes tokens
  def forge_url(input, which, token)
    host = forge_host(input)
    owner = NixRef.need(input, "owner")
    repo = NixRef.need(input, "repo")
    case input["type"]
    when "github"
      if token
        api = host == "github.com" ? "api.github.com" : "#{host}/api/v3"
        return "https://#{api}/repos/#{owner}/#{repo}/tarball/#{NixUtil.percent_encode(which, "/")}"
      end
      # codeload answers both what a branch points to and what it holds, without a rate limit
      return "https://codeload.github.com/#{owner}/#{repo}/tar.gz/#{NixUtil.percent_encode(which, "/")}" if host == "github.com"
      "https://#{host}/#{owner}/#{repo}/archive/#{NixUtil.percent_encode(which, "/")}.tar.gz"
    when "gitlab"
      "https://#{host}/api/v4/projects/#{NixUtil.percent_encode(owner)}%2F#{NixUtil.percent_encode(repo)}" \
        "/repository/archive.tar.gz?sha=#{NixUtil.percent_encode(which)}"
    else "https://#{host}/#{owner}/#{repo}/archive/#{NixUtil.percent_encode(which, "/")}.tar.gz"
    end
  end

  def forge(input)
    rev = input["rev"]
    request = forge_request(input, rev || input["ref"] || "HEAD")
    url = request["url"]
    known = cached_tree("forge:" + url, !rev.nil?)
    return known if known
    NixUtil.log("fetching '#{NixRef.show(input)}'...")
    with_tmp do |tmp|
      archive = "#{tmp}/a.tar.gz"
      request["dest"] = archive
      @host.ask("download", request)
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
      remember_tree("forge:" + forge_request(input, rev)["url"], fetched) unless input["rev"]   # the commit itself is now known too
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
