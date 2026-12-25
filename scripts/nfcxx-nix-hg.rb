# Mercurial repositories as flake inputs (docs/notes/nix.md, "Mercurial"). A part of scripts/nfcxx-nix-helper.rb. hg runs outside the
# namespace, with the user's configuration and credentials, but without the configuration of the repository that it reads: its hooks and
# extensions are programs.
require "fileutils"
require_relative "nfcxx-nix-host"
require_relative "nfcxx-nix-ref"

# FETCHER runs programs and has the caches (nfcxx-nix-fetch.rb)
class NixHg
  CACHE = "/nix/var/nix/nfcxx-cache/hg"
  OPTIONS = %w[type url ref rev revCount narHash dir name].freeze
  SCHEMES = %w[http https ssh file].freeze
  PLAIN = { "HGPLAIN" => "+strictflags", "HGENCODING" => "UTF-8" }.freeze
  QUIET = PLAIN.merge({ "HGRCSKIPREPO" => "1" }).freeze

  def initialize(host, fetcher)
    @host = host
    @fetcher = fetcher
  end

  # {path, locked, info} for INPUT; QUIET: no warning about uncommitted changes
  def fetch(input, quiet)
    input.keys.each { |key| raise NixError, "input attribute '#{key}' not supported by scheme 'hg'" unless OPTIONS.include?(key) }
    url = NixRef.need(input, "url")
    url = "file://" + url if url.start_with?("/")
    check_url(url)
    ref = input["ref"]
    rev = input["rev"]
    if ref && !ref.match?(/\A[a-zA-Z0-9@][a-zA-Z0-9_.\/@+-]*\z/)
      raise NixError, "invalid Mercurial branch/tag name '#{ref}'"
    end
    raise NixError, "'#{rev}' is not a Mercurial changeset hash" if rev && !(NixRef.rev?(rev) && rev.length == 40)
    locked = { "type" => "hg", "url" => url }
    local = local_path(url)
    if local
      raise NixError, "'#{local}' is not a Mercurial repository" unless File.directory?("#{local}/.hg")
      if ref.nil? && rev.nil? && !hg_out(local, ["status", "--modified", "--added", "--removed"]).empty?
        return dirty_tree(local, locked, quiet)
      end
    end
    repo = local || with_repo(url) { |at| bring(at, url, ref || "default", rev) }
    about = changeset(repo, rev || known(url, ref || "default") || ref || "default")
    raise NixError, "Mercurial repository '#{url}' has no revision '#{rev || ref || "default"}': #{about["err"].strip}" if about["status"] != 0
    node, number, branch = about["out"].split(" ", 3)
    path = tree(repo, node)
    locked["ref"] = branch
    locked["rev"] = node
    locked["revCount"] = number.to_i
    locked["narHash"] = @fetcher.nar_hash(path)
    { "path" => path, "locked" => locked, "info" => {} }
  end

  # The new lock file NAME of a flake in the repository REPO: known to Mercurial, and committed with MESSAGE unless that is nil. This is the
  # user's own work there, so a commit runs the repository's hooks.
  def add(repo, name, message)
    @fetcher.try(["hg", "-R", repo, "add", "--quiet", "--", "path:" + name], cwd: repo, env: QUIET)
    return unless message
    @fetcher.run(["hg", "-R", repo, "commit", "--quiet", "--message=" + message, "--", "path:" + name], cwd: repo, env: PLAIN)
  end

  private

  def hg(repo, args, file = "")
    result = @fetcher.try(["hg", "-R", @fetcher.outside(repo), "--noninteractive"] + args, env: QUIET, file: file)
    raise NixError, "Mercurial inputs need the program 'hg' on the PATH" if result["status"] == 127
    result
  end

  def hg_out(repo, args, file = "")
    result = hg(repo, args, file)
    raise NixError, "'hg #{args[0]}' failed in '#{repo}': #{result["err"].strip}" if result["status"] != 0
    result["out"].strip
  end

  # nothing that hg takes for an option, a command, or a repository of another kind
  def check_url(url)
    m = %r{\A([a-z]+)://([^/]*)}.match(url)
    host = m && NixUtil.percent_decode(m[2]).split("@")[-1]
    return if m && SCHEMES.include?(m[1]) && !m[2].start_with?("-") && !(host || "").start_with?("-") && !url.match?(/[\r\n\0]/)
    raise NixError, "invalid Mercurial URL '#{url}'"
  end

  def local_path(url)
    return nil unless url.start_with?("file://")
    path = NixUtil.percent_decode(url.delete_prefix("file://").split("?", 2)[0] || "")
    raise NixError, "Mercurial URL '#{url}' has no absolute path" unless path.start_with?("/")
    NixUtil.canon_path(path)
  end

  # node, number and branch of REV
  def changeset(repo, rev) = hg(repo, ["log", "--limit=1", "--rev=" + rev, "--template={node} {rev} {branch}"])

  def key(url, ref) = "hgref:#{url} #{ref}"

  # the changeset that REF of a remote repository was a short time ago
  def known(url, ref) = local_path(url) ? nil : @fetcher.cached(key(url, ref))

  # the repository, without files, that has what was pulled from URL
  def with_repo(url)
    repo = "#{CACHE}/#{@host.ask("sha256", { "text" => url })[0, 32]}"
    FileUtils.mkdir_p(CACHE)
    File.open("#{repo}.lock", File::RDWR | File::CREAT, 0o600) do |lock|
      lock.flock(File::LOCK_EX)
      result = File.directory?("#{repo}/.hg") ? nil : @fetcher.try(["hg", "init", "--", @fetcher.outside(repo)], env: QUIET)
      raise NixError, "Mercurial inputs need the program 'hg' on the PATH" if result && result["status"] == 127
      yield repo
    end
    repo
  end

  # brings REV, or else what REF is now, into REPO
  def bring(repo, url, ref, rev)
    wanted = rev || known(url, ref)
    return if wanted && changeset(repo, wanted)["status"] == 0
    NixUtil.log("fetching Mercurial repository '#{url}'...")
    hg_out(repo, ["pull", "--quiet", "--", url])
    return if rev
    about = changeset(repo, ref)
    @fetcher.remember(key(url, ref), about["out"].split(" ", 2)[0]) if about["status"] == 0
  end

  # the files that Mercurial knows, as they are now
  def dirty_tree(local, locked, quiet)
    raise NixError, "Mercurial tree '#{local}' is unclean" unless @host.ask("allowDirty")
    NixUtil.warning("Mercurial tree '#{local}' is dirty") if !quiet && @host.ask("warnDirty")
    path = @fetcher.with_tmp do |tmp|
      hg_out(local, ["status", "--clean", "--modified", "--added", "--no-status", "--print0"], "#{tmp}/list")
      @host.ask("copyFiles", { "from" => local, "list" => "#{tmp}/list", "to" => "#{tmp}/x" })
      @fetcher.add("#{tmp}/x")
    end
    locked["ref"] = hg_out(local, ["branch"])
    locked["narHash"] = @fetcher.nar_hash(path)
    { "path" => path, "locked" => locked, "info" => {} }
  end

  # the files of the changeset NODE as they are in the repository, in the store
  def tree(repo, node)
    key = "hgrev:" + node
    known = @fetcher.cached(key, true)
    return known if known && @fetcher.valid?(known)
    path = @fetcher.with_tmp do |tmp|
      hg_out(repo, ["archive", "--no-decode", "--type=files", "--rev=" + node, "--", @fetcher.outside("#{tmp}/x")])
      FileUtils.rm_f("#{tmp}/x/.hg_archival.txt")   # written by hg
      @fetcher.add("#{tmp}/x")
    end
    @fetcher.remember(key, path)
    path
  end
end
