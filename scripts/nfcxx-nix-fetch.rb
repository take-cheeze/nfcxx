# Fetches what flake references name (docs/notes/nix.md, "Flakes"): registries, forges, tarballs, Git repositories and paths. A
# part of scripts/nfcxx-nix-helper.rb. nfcnix does the transfers, the unpacking, the hashing and the store, and runs Git outside
# the namespace (tools/nix/fetch.cpp has the requests).
require "fileutils"
require "json"
require_relative "nfcxx-nix-host"
require_relative "nfcxx-nix-ref"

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
  CACHE = "/nix/var/nix/nfcxx-cache"
  # files are taken as committed: no line-end conversion and no filters, whatever .gitattributes says
  PLAIN = "* -text -eol -crlf -ident -filter -working-tree-encoding -export-ignore -export-subst\n"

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

  # QUIET: no warning about uncommitted changes
  def fetch(input, quiet = false)
    input = resolve(input)
    wanted = input["narHash"]
    if wanted   # the content is known: it may be here already
      path = @host.ask("sourceWithHash", { "narHash" => wanted })
      return NixFetched.new(path, input) if path
    end
    type = input["type"] || ""
    fetched =
      case type
      when "github", "gitlab", "sourcehut" then forge(input)
      when "tarball", "file" then download(input)
      when "git" then git(input, quiet)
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

  # runs a program outside of the namespace; its status, out and err. FILE takes the output in place of out.
  def try(argv, cwd: "", env: {}, file: "")
    @host.ask("run", { "argv" => argv, "cwd" => cwd, "env" => env, "file" => file, "try" => true })
  end

  # its output; an error when it fails
  def run(argv, cwd: "", env: {}, file: "")
    @host.ask("run", { "argv" => argv, "cwd" => cwd, "env" => env, "file" => file, "try" => false })["out"]
  end

  # a path as programs outside of the namespace see it
  def outside(path)
    path == "/nix" || path.start_with?("/nix/") ? @host.info["store"] + path : path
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

  # --- Git ---

  def git_out(dir, args) = run(["git", "-C", outside(dir), "-c", "core.quotePath=false"] + args).strip

  def commit?(repo, rev) = try(["git", "-C", outside(repo), "cat-file", "-e", rev + "^{commit}"])["status"] == 0

  def git(input, quiet)
    url = NixRef.need(input, "url")
    rev = input["rev"]
    ref = input["ref"]
    submodules = input["submodules"] == true
    shallow = input["shallow"] == true
    url = "file://" + url if url.start_with?("/")
    # git reads URLs that start with "-" as options, and ext:: ones as commands
    raise NixError, "invalid Git URL '#{url}'" if url.empty? || url.start_with?("-") || url.include?("::")
    if ref && (ref.start_with?("-") || ref.include?("..") || ref.match?(/[ ~^:?*\[\\\n]/))
      raise NixError, "invalid Git branch/tag name '#{ref}'"
    end
    raise NixError, "'#{rev}' is not a Git commit hash" if rev && !NixRef.rev?(rev)
    locked = { "type" => "git", "url" => url }
    locked["submodules"] = true if submodules
    locked["shallow"] = true if shallow
    local = url.start_with?("file://") ? NixUtil.percent_decode(url.delete_prefix("file://")).split("?", 2)[0] : nil
    asked = !ref.nil?
    if local && ref.nil? && rev.nil? && NixUtil.exists?("#{local}/.git")
      head = try(["git", "-C", outside(local), "rev-parse", "--verify", "HEAD^{commit}"])
      rev = head["out"].strip if head["status"] == 0
      status = ["status", "--porcelain", "--untracked-files=no", submodules ? "--ignore-submodules=none" : "--ignore-submodules=all"]
      return dirty_tree(local, rev, locked, submodules, quiet) if rev.nil? || !git_out(local, status).empty?
      branch = try(["git", "-C", outside(local), "symbolic-ref", "HEAD"])
      ref = branch["status"] == 0 ? branch["out"].strip : "HEAD"
      url = "file://" + local
    end
    repo = "#{CACHE}/git/#{@host.ask("sha256", { "text" => url })[0, 32]}"
    FileUtils.mkdir_p("#{CACHE}/git")
    File.open("#{repo}.lock", File::RDWR | File::CREAT, 0o600) do |lock|
      lock.flock(File::LOCK_EX)
      unless File.exist?("#{repo}/HEAD")
        run(["git", "init", "--quiet", "--bare", outside(repo)])
        FileUtils.mkdir_p("#{repo}/info")
        File.write("#{repo}/info/attributes", PLAIN)
      end
      source = local ? outside(local) : url
      ref ||= remembered("githead:" + url) do
        out = run(["git", "ls-remote", "--symref", "--", source, "HEAD"])
        out.start_with?("ref: ") ? out.delete_prefix("ref: ").split(/[\t\n]/)[0] : "HEAD"
      end
      rev = git_fetch(repo, url, source, ref, rev, shallow) unless rev && commit?(repo, rev)
      path = git_tree(repo, rev, url, source, submodules)
      locked["ref"] = ref if ref != "HEAD" || asked
      locked["rev"] = rev
      locked["narHash"] = nar_hash(path)
      locked["lastModified"] = git_out(repo, ["log", "-1", "--format=%ct", "--no-show-signature", rev]).to_i
      locked["revCount"] = git_out(repo, ["rev-list", "--count", rev]).to_i unless shallow
      NixFetched.new(path, locked)
    end
  end

  # the files that Git knows, as they are now
  def dirty_tree(local, rev, locked, submodules, quiet)
    NixUtil.warning("Git tree '#{local}' is dirty") if !quiet && @host.ask("warnDirty")
    path = with_tmp do |tmp|
      list = ["git", "-C", outside(local), "ls-files", "-z", "--cached"]
      list << "--recurse-submodules" if submodules
      run(list, file: "#{tmp}/list")
      @host.ask("copyFiles", { "from" => local, "list" => "#{tmp}/list", "to" => "#{tmp}/x" })
      add("#{tmp}/x")
    end
    locked["narHash"] = nar_hash(path)
    locked["lastModified"] = 0
    return NixFetched.new(path, locked) if rev.nil?
    locked["lastModified"] = git_out(local, ["log", "-1", "--format=%ct", "--no-show-signature", "HEAD"]).to_i
    NixFetched.new(path, locked, { "dirtyRev" => rev + "-dirty", "dirtyShortRev" => rev[0, 7] + "-dirty" })
  end

  # brings REV, or else what REF points to, into REPO: the commit
  def git_fetch(repo, url, source, ref, rev, shallow)
    key = "gitref:#{url} #{ref}"
    unless rev
      known = cached(key)
      return known if known && commit?(repo, known)
    end
    NixUtil.log("fetching Git repository '#{url}'...")
    command = ["git", "-C", outside(repo), "fetch", "--quiet", "--force", "--no-write-fetch-head"]
    command << "--depth=1" if shallow
    command += ["--", source]
    full = ref.start_with?("refs/") || ref == "HEAD" ? ref : "refs/heads/" + ref
    result = try(command + [rev && shallow ? rev : full + ":refs/nfcxx/head"])
    if result["status"] != 0 && full != ref   # a tag
      tag = try(command + ["refs/tags/#{ref}:refs/nfcxx/head"])
      result = tag if tag["status"] == 0
    end
    if rev.nil?
      raise NixError, "cannot fetch '#{ref}' of Git repository '#{url}': #{result["err"].strip}" if result["status"] != 0
      rev = git_out(repo, ["rev-parse", "refs/nfcxx/head^{commit}"])
      remember(key, rev)
    elsif !commit?(repo, rev)
      result = try(command + [rev])
      if result["status"] != 0
        raise NixError, "Git revision '#{rev}' does not exist in ref '#{ref}' of '#{url}': #{result["err"].strip}"
      end
    end
    rev
  end

  # the files of commit REV, in the store
  def git_tree(repo, rev, url, source, submodules)
    key = "gitrev:#{rev}#{submodules ? ":sub:" + url : ""}"
    known = cached(key, true)
    return known if known && valid?(known)
    path = with_tmp do |tmp|
      Dir.mkdir("#{tmp}/x")
      submodules ? checkout_all(repo, rev, url, source, tmp) : checkout(repo, rev, tmp)
      add("#{tmp}/x")
    end
    remember(key, path)
    path
  end

  # files as they are in the repository: a private git directory, whose own attributes turn all conversions off
  def checkout(repo, rev, tmp)
    run(["git", "init", "--quiet", "--bare", "--template=", outside("#{tmp}/g")])
    FileUtils.mkdir_p("#{tmp}/g/info")
    FileUtils.mkdir_p("#{tmp}/g/objects/info")
    objects = git_out(repo, ["rev-parse", "--path-format=absolute", "--git-path", "objects"])
    File.write("#{tmp}/g/objects/info/alternates", objects + "\n")
    File.write("#{tmp}/g/info/attributes", PLAIN)
    command = ["git", "--git-dir=" + outside("#{tmp}/g"), "--work-tree=" + outside("#{tmp}/x"), "-c", "core.autocrlf=false",
               "-c", "core.symlinks=true"]
    env = { "GIT_INDEX_FILE" => outside("#{tmp}/index") }
    run(command + ["read-tree", rev], cwd: "#{tmp}/x", env: env)
    run(command + ["checkout-index", "--all"], cwd: "#{tmp}/x", env: env)
  end

  def checkout_all(repo, rev, url, source, tmp)
    git = ["git", "-C", outside("#{tmp}/x")]
    run(["git", "init", "--quiet", outside("#{tmp}/x")])
    run(git + ["fetch", "--quiet", outside(repo), "+refs/*:refs/*"])
    run(git + ["remote", "add", "origin", source])
    run(git + ["-c", "advice.detachedHead=false", "checkout", "--quiet", rev])
    run(git + ["submodule", "--quiet", "update", "--init", "--recursive"])
    strip_git("#{tmp}/x")
  end

  def strip_git(dir)
    Dir.children(dir).each do |name|
      path = "#{dir}/#{name}"
      if name == ".git" then FileUtils.rm_rf(path)
      elsif File.directory?(path) && !File.symlink?(path) then strip_git(path)
      end
    end
  end
end
