# Git repositories as flake inputs (docs/notes/nix.md, "Git"): branches, commits, submodules, LFS files, export-ignore and signed
# commits. A part of scripts/nfcxx-nix-helper.rb. Git runs outside the namespace, with the user's configuration and credentials.
require "fileutils"
require "json"
require_relative "nfcxx-nix-host"
require_relative "nfcxx-nix-ref"

# FETCHER runs programs and has the caches (nfcxx-nix-fetch.rb)
class NixGit
  CACHE = "/nix/var/nix/nfcxx-cache/git"
  # files are taken as committed: no line-end conversion and no filters, whatever .gitattributes says
  PLAIN = "* -text -eol -crlf -ident -filter -working-tree-encoding -export-ignore -export-subst\n"
  OPTIONS = %w[type url dir narHash lastModified dirtyRev dirtyShortRev].freeze + NixRef::GIT + %w[rev ref revCount name]
  ONLY_COMMITTED = { "GIT_ATTR_NOSYSTEM" => "1" }.freeze

  def initialize(host, fetcher)
    @host = host
    @fetcher = fetcher
  end

  def self.check_options(input)
    input.each do |key, value|
      raise NixError, "input attribute '#{key}' not supported by scheme 'git'" unless OPTIONS.include?(key)
      if NixRef::FLAGS.include?(key) && value != true && value != false
        raise NixError, "input attribute '#{key}' is not a Boolean"
      end
    end
    if input["exportIgnore"] == true && input["submodules"] == true
      raise NixError, "exportIgnore and submodules are not supported together yet"
    end
  end

  # whether the commit has to be signed
  def self.verify?(input)
    return input["verifyCommit"] if input.key?("verifyCommit")
    !NixRef.public_keys(input).empty?
  end

  # {path, locked, info} for INPUT; QUIET: no warning about uncommitted changes
  def fetch(input, quiet)
    NixGit.check_options(input)
    url = NixRef.need(input, "url")
    rev = input["rev"]
    ref = input["ref"]
    shallow = input["shallow"] == true
    url = "file://" + url if url.start_with?("/")
    check_url(url)
    if ref && (ref.start_with?("-") || ref.include?("..") || ref.match?(/[ ~^:?*\[\\\n]/))
      raise NixError, "invalid Git branch/tag name '#{ref}'"
    end
    raise NixError, "'#{rev}' is not a Git commit hash" if rev && !NixRef.rev?(rev)
    locked = input.dup
    %w[dir narHash lastModified revCount name dirtyRev dirtyShortRev].each { |key| locked.delete(key) }
    locked["url"] = url
    local = local_path(url)
    asked = !ref.nil?
    if local && ref.nil? && rev.nil? && NixUtil.exists?("#{local}/.git")
      head = try(["git", "-C", outside(local), "rev-parse", "--verify", "HEAD^{commit}"])
      rev = head["out"].strip if head["status"] == 0
      ignore = input["submodules"] == true ? "--ignore-submodules=none" : "--ignore-submodules=all"
      if rev.nil? || !git_out(local, ["status", "--porcelain", "--untracked-files=no", ignore]).empty?
        return dirty_tree(local, rev, input, locked, quiet)
      end
      branch = try(["git", "-C", outside(local), "symbolic-ref", "HEAD"])
      ref = branch["status"] == 0 ? branch["out"].strip : "HEAD"
      url = "file://" + local
    end
    repo = nil
    if local
      ref ||= head_of(url)
      rev ||= local_commit(local, ref)
      if rev && complete?(local) && commit?(local, rev)   # nothing to bring
        repo = local
        if git_out(local, ["rev-parse", "--is-shallow-repository"]) == "true"   # so its history says nothing, as in Nix
          shallow = true
          locked["shallow"] = true
        end
      end
    end
    repo ||= with_repo(url, shallow) do |at|
      ref ||= @fetcher.remembered("githead:" + url) { head_of(url) }
      rev = bring(at, url, ref, rev, shallow, input["allRefs"] == true) unless rev && commit?(at, rev)
    end
    verify(repo, rev, input) if NixGit.verify?(input)
    path = tree(repo, rev, url, input)
    locked["ref"] = ref if ref != "HEAD" || asked
    locked["rev"] = rev
    locked["narHash"] = @fetcher.nar_hash(path)
    locked["lastModified"] = git_out(repo, ["log", "-1", "--format=%ct", "--no-show-signature", rev]).to_i
    locked["revCount"] = git_out(repo, ["rev-list", "--count", rev]).to_i unless shallow
    { "path" => path, "locked" => locked, "info" => {} }
  end

  # what is not committed in the repository that INPUT names, for the flake's fingerprint: the paths of changed and of deleted files
  def changes(input)
    local = local_path(input["url"])
    result = { "modified" => [], "deleted" => [] }
    @fetcher.with_tmp do |tmp|
      run(["git", "-C", outside(local), "status", "--porcelain=v1", "-z", "--no-renames", "--untracked-files=no", "--ignore-submodules=all"],
          file: "#{tmp}/list")
      names("#{tmp}/list").each { |entry| result[entry[0, 2].include?("D") ? "deleted" : "modified"] << entry[3..].force_encoding("UTF-8") }
    end
    result
  end

  private

  def try(argv, cwd: "", env: {}, file: "", input: "", input_file: "")
    @fetcher.try(argv, cwd: cwd, env: env, file: file, input: input, input_file: input_file)
  end

  def run(argv, cwd: "", env: {}, file: "", input_file: "")
    @fetcher.run(argv, cwd: cwd, env: env, file: file, input_file: input_file)
  end

  def outside(path) = @fetcher.outside(path)

  def git_out(dir, args) = run(["git", "-C", outside(dir), "-c", "core.quotePath=false"] + args).strip

  def commit?(repo, rev) = try(["git", "-C", outside(repo), "cat-file", "-e", rev + "^{commit}"])["status"] == 0

  # not a partial clone, which gets files from its server when they are read
  def complete?(repo) = try(["git", "-C", outside(repo), "config", "--get", "extensions.partialClone"])["status"] != 0

  # the commit that a branch or tag of a repository on this computer points to, or nil
  def local_commit(repo, ref)
    names = ref.start_with?("refs/") || ref == "HEAD" ? [ref] : ["refs/heads/" + ref, "refs/tags/" + ref]
    names.each do |name|
      result = try(["git", "-C", outside(repo), "rev-parse", "--quiet", "--verify", name + "^{commit}"])
      return result["out"].strip if result["status"] == 0
    end
    nil
  end

  # git reads URLs that start with "-" as options, and ext:: ones as commands
  def check_url(url)
    raise NixError, "invalid Git URL '#{url}'" if url.empty? || url.start_with?("-") || url.include?("::")
  end

  def local_path(url)
    url.start_with?("file://") ? NixUtil.percent_decode(url.delete_prefix("file://")).split("?", 2)[0] : nil
  end

  # what programs outside of the namespace fetch URL from
  def source(url)
    local = local_path(url)
    local ? outside(local) : url
  end

  # --- bringing commits here ---

  def head_of(url)
    out = run(["git", "ls-remote", "--symref", "--", source(url), "HEAD"])
    out.start_with?("ref: ") ? out.delete_prefix("ref: ").split(/[\t\n]/)[0] : "HEAD"
  end

  # The bare repository that has what was fetched from URL. A shallow one is on its own: the history that ends early would give
  # wrong revCounts to everyone else.
  def with_repo(url, shallow)
    repo = "#{CACHE}/#{@host.ask("sha256", { "text" => url + (shallow ? "\nshallow" : "") })[0, 32]}"
    FileUtils.mkdir_p(CACHE)
    File.open("#{repo}.lock", File::RDWR | File::CREAT, 0o600) do |lock|
      lock.flock(File::LOCK_EX)
      run(["git", "init", "--quiet", "--bare", outside(repo)]) unless File.exist?("#{repo}/HEAD")
      yield repo
    end
    repo
  end

  # brings REV, or else what REF points to, into REPO: the commit. ALL: REV can be on any ref.
  def bring(repo, url, ref, rev, shallow, all)
    key = "gitref:#{url} #{ref}"
    unless rev || local_path(url)   # what is here can be asked every time
      known = @fetcher.cached(key)
      return known if known && commit?(repo, known)
    end
    NixUtil.log("fetching Git repository '#{url}'...") unless local_path(url)
    result = nil
    full = ref.start_with?("refs/") || ref == "HEAD" ? ref : "refs/heads/" + ref
    unless rev && (shallow || all)
      result = transfer(repo, url, full + ":refs/nfcxx/head", shallow)
      if result["status"] != 0 && full != ref   # a tag
        tag = transfer(repo, url, "refs/tags/#{ref}:refs/nfcxx/head", shallow)
        result = tag if tag["status"] == 0
      end
    end
    if rev.nil?
      raise NixError, "cannot fetch '#{ref}' of Git repository '#{url}': #{result["err"].strip}" if result["status"] != 0
      rev = git_out(repo, ["rev-parse", "refs/nfcxx/head^{commit}"])
      @fetcher.remember(key, rev)
    elsif !commit?(repo, rev)
      result = transfer(repo, url, rev, shallow)
      # a server can refuse a commit that no ref points to
      result = transfer(repo, url, "refs/*:refs/nfcxx/all/*", false) unless commit?(repo, rev)
      unless commit?(repo, rev)
        raise NixError, "Git revision '#{rev}' does not exist in #{all ? "any ref" : "ref '#{ref}'"} of '#{url}': #{result["err"].strip}"
      end
    end
    rev
  end

  def transfer(repo, url, what, shallow)
    command = ["git", "-C", outside(repo), "fetch", "--quiet", "--force", "--no-write-fetch-head", "--no-tags"]
    if shallow   # plain HTTP servers cannot do it
      result = try(command + ["--depth=1", "--", source(url), what])
      return result if result["status"] == 0
    end
    try(command + ["--", source(url), what])
  end

  # --- signed commits ---

  # Only SSH signatures by one of the keys that INPUT has count; the user's own GPG and SSH settings do not.
  def verify(repo, rev, input)
    @fetcher.with_tmp do |tmp|
      signers = ""
      NixRef.public_keys(input).each do |key|
        type = key["type"] || NixRef::KEY_TYPE
        text = key["key"] || ""
        raise NixError, "invalid public key '#{text}' of type '#{type}'" unless type.match?(/\A\S+\z/) && text.match?(/\A\S+\z/)
        signers += "* #{type} #{text}\n"
      end
      File.write("#{tmp}/signers", signers)
      command = ["git", "-C", outside(repo), "-c", "gpg.ssh.allowedSignersFile=" + outside("#{tmp}/signers"),
                 "-c", "gpg.ssh.program=ssh-keygen"]
      %w[gpg.program gpg.openpgp.program gpg.x509.program].each { |name| command += ["-c", name + "=false"] }
      result = try(command + ["verify-commit", rev], env: { "LC_ALL" => "C" })
      return if result["status"] == 0
      raise NixError, "Commit signature verification on commit #{rev} failed: #{result["err"].strip}"
    end
  end

  # --- files ---

  # the files that Git knows, as they are now
  def dirty_tree(local, rev, input, locked, quiet)
    raise NixError, "Git tree '#{local}' is dirty" unless @host.ask("allowDirty")
    NixUtil.warning("Git tree '#{local}' is dirty") if !quiet && @host.ask("warnDirty")
    if NixGit.verify?(input)
      raise NixError, "commit verification is required for Git repository '#{NixRef.show(input.merge({ "url" => locked["url"] }))}', but it's dirty"
    end
    path = @fetcher.with_tmp do |tmp|
      list = ["git", "-C", outside(local), "ls-files", "-z", "--cached"]
      list << "--recurse-submodules" if input["submodules"] == true
      run(list, file: "#{tmp}/list")
      @host.ask("copyFiles", { "from" => local, "list" => "#{tmp}/list", "to" => "#{tmp}/x" })
      drop_ignored(["git", "-C", outside(local)], {}, [], "#{tmp}/list", tmp, "#{tmp}/x", true) if input["exportIgnore"] == true
      @fetcher.add("#{tmp}/x")
    end
    locked["narHash"] = @fetcher.nar_hash(path)
    locked["lastModified"] = 0
    return { "path" => path, "locked" => locked, "info" => {} } if rev.nil?
    locked["lastModified"] = git_out(local, ["log", "-1", "--format=%ct", "--no-show-signature", "HEAD"]).to_i
    { "path" => path, "locked" => locked, "info" => { "dirtyRev" => rev + "-dirty", "dirtyShortRev" => rev[0, 7] + "-dirty" } }
  end

  # the files of commit REV, in the store
  def tree(repo, rev, url, input)
    # as in Nix, a pattern for directories only ("x/") counts where Git has a work tree to look at
    local = local_path(url)
    work_tree = !local.nil? && NixUtil.exists?("#{local}/.git")
    key = "gitrev:" + rev
    key += ":files:" + url if input["submodules"] == true
    key += ":lfs" if input["lfs"] == true
    key += work_tree ? ":ignore-dirs" : ":ignore" if input["exportIgnore"] == true
    known = @fetcher.cached(key, true)
    return known if known && @fetcher.valid?(known)
    path = @fetcher.with_tmp do |tmp|
      Dir.mkdir("#{tmp}/x")
      write_files(repo, rev, url, input, tmp, "#{tmp}/x", work_tree)
      @fetcher.add("#{tmp}/x")
    end
    @fetcher.remember(key, path)
    path
  end

  # Writes the files as they are in the repository to TO. A private git directory, whose own attributes turn all conversions off.
  def write_files(repo, rev, url, input, tmp, to, work_tree)
    dir = @host.ask("makeTmp")
    begin
      run(["git", "init", "--quiet", "--bare", "--template=", outside("#{dir}/g")])
      FileUtils.mkdir_p("#{dir}/g/info")
      FileUtils.mkdir_p("#{dir}/g/objects/info")
      objects = git_out(repo, ["rev-parse", "--path-format=absolute", "--git-path", "objects"])
      File.write("#{dir}/g/objects/info/alternates", objects + "\n")
      File.write("#{dir}/g/info/attributes", PLAIN)
      command = ["git", "--git-dir=" + outside("#{dir}/g"), "--work-tree=" + outside(to), "-c", "core.autocrlf=false",
                 "-c", "core.symlinks=true", "-c", "core.attributesFile=/dev/null"]
      env = ONLY_COMMITTED.merge({ "GIT_INDEX_FILE" => outside("#{dir}/index") })
      run(command + ["read-tree", rev], cwd: to, env: env)
      run(command + ["checkout-index", "--all"], cwd: to, env: env)
      File.delete("#{dir}/g/info/attributes")   # from here on they count
      if input["lfs"] == true || input["exportIgnore"] == true
        run(command + ["ls-files", "-z", "--cached"], cwd: to, env: env, file: "#{dir}/list")
        drop_ignored(command, env, ["--cached"], "#{dir}/list", dir, to, work_tree) if input["exportIgnore"] == true
        lfs_files(command, env, "#{dir}/list", dir, to, url) if input["lfs"] == true
      end
      submodules(repo, command, env, rev, url, input, dir, to) if input["submodules"] == true
    ensure
      @host.ask("removeTmp", { "path" => dir })
    end
  end

  def names(file) = File.binread(file).split("\0")

  # the paths in the file LIST for which the attribute NAME is VALUE; relative to the top of the tree
  def with_attribute(command, env, from, name, value, list, dir, cwd)
    run(command + ["check-attr", "-z", "--stdin"] + from + [name], cwd: cwd, env: env, file: "#{dir}/attributes", input_file: list)
    result = []
    fields = names("#{dir}/attributes")
    at = 0
    while at + 2 < fields.size
      result << fields[at] if fields[at + 2] == value
      at += 3
    end
    result
  end

  # Removes what .gitattributes marks as export-ignore from TREE, whose files the file LIST names. SLASH: patterns that are only
  # for directories ("x/") count.
  def drop_ignored(command, env, from, list, dir, tree, slash)
    files = names(list)
    return unless files.any? { |file| file == ".gitattributes" || file.end_with?("/.gitattributes") } || from.empty?
    all = {}
    files.each do |file|
      all[file] = true
      at = file.rindex("/")
      while at
        above = file[0, slash ? at + 1 : at]
        break if all.key?(above)
        all[above] = true
        at = at == 0 ? nil : file.rindex("/", at - 1)
      end
    end
    File.binwrite("#{dir}/all", all.keys.join("\0") + "\0")
    with_attribute(command, env, from, "export-ignore", "set", "#{dir}/all", dir, tree).each do |path|
      FileUtils.rm_rf("#{tree}/#{path.delete_suffix("/")}")
    end
  end

  # --- submodules ---

  def submodules(repo, command, env, rev, url, input, dir, to)
    return unless File.file?("#{to}/.gitmodules") && !File.symlink?("#{to}/.gitmodules")
    run(["git", "config", "-z", "--blob", rev + ":.gitmodules", "--list"], cwd: repo, file: "#{dir}/modules")
    urls = {}
    paths = {}
    names("#{dir}/modules").each do |entry|
      key, value = entry.split("\n", 2)
      next unless value && key.start_with?("submodule.")
      if key.end_with?(".url") then urls[key[10...-4]] = value
      elsif key.end_with?(".path") then paths[value] = key[10...-5]
      end
    end
    run(command + ["ls-files", "-z", "--stage"], cwd: to, env: env, file: "#{dir}/stage")
    names("#{dir}/stage").each do |entry|
      about, path = entry.split("\t", 2)
      mode, commit = about.split(" ")
      next unless mode == "160000" && paths.key?(path)
      from = urls[paths[path]]
      raise NixError, "submodule '#{path}' of '#{url}' has no URL" unless from
      submodule(url, path, submodule_url(url, from), commit, input, dir, "#{to}/#{path}")
    end
  end

  def submodule(parent, path, url, rev, input, dir, to)
    check_url(url)
    local = local_path(parent)
    # Git too lets only local repositories name local ones
    raise NixError, "submodule '#{path}' of '#{parent}' has the local URL '#{url}'" if url.start_with?("file:") && local.nil?
    # a checkout has the commits that are not pushed yet
    here = local && "#{local}/#{path}"
    if here && NixUtil.exists?("#{here}/.git") && complete?(here) && commit?(here, rev)
      return write_files(here, rev, "file://" + NixUtil.percent_encode(here, "/"), input, dir, to, false)
    end
    repo = with_repo(url, true) { |at| bring(at, url, "HEAD", rev, true, true) unless commit?(at, rev) }
    write_files(repo, rev, url, input, dir, to, false)
  end

  # URL as .gitmodules has it, from the repository PARENT
  def submodule_url(parent, url)
    if url.start_with?("./") || url.start_with?("../")
      base = parent.split("?", 2)[0].delete_suffix("/")
      while url.start_with?("./") || url.start_with?("../")
        if url.start_with?("./") then url = url[2..]
        else
          url = url[3..]
          base = base[0, base.rindex("/")]
        end
      end
      raise NixError, "relative submodule URL goes above '#{parent}'" if base.end_with?(":/") || !base.include?("://")
      return "#{base}/#{url}"
    end
    return "file://" + NixUtil.percent_encode(url, "/") if url.start_with?("/")
    return url if url.include?("://")
    m = %r{\A([^/:]+):(.*)\z}.match(url)   # user@host:path
    raise NixError, "invalid submodule URL '#{url}'" unless m
    "ssh://#{m[1]}/#{m[2].delete_prefix("/")}"
  end

  # --- LFS: files that the repository has only a pointer to ---

  def lfs_files(command, env, list, dir, to, url)
    wanted = {}   # [oid, size] => paths
    with_attribute(command, env, ["--cached"], "filter", "lfs", list, dir, to).each do |path|
      file = "#{to}/#{path}"
      next if File.symlink?(file) || !File.file?(file) || File.size(file) > 1024
      text = File.binread(file)
      next unless text.start_with?("version https://git-lfs.github.com/spec/v1\n")
      oid = text.match(/^oid sha256:([0-9a-f]{64})$/)
      size = text.match(/^size ([0-9]{1,18})$/)
      raise NixError, "'#{path}' of '#{url}' is not a valid LFS pointer" unless oid && size
      (wanted[[oid[1], size[1].to_i]] ||= []) << file
    end
    return if wanted.empty?
    local = local_path(url)
    server = nil
    wanted.keys.each_slice(100) do |some|
      missing = some
      if local   # as git-lfs keeps them
        store = git_out(local, ["rev-parse", "--path-format=absolute", "--git-path", "lfs/objects"])
        missing = some.reject do |oid, size|
          file = "#{store}/#{oid[0, 2]}/#{oid[2, 2]}/#{oid}"
          File.file?(file) && put_lfs(file, oid, size, wanted[[oid, size]])
        end
        next if missing.empty?
        raise NixError, "LFS object #{missing[0][0]} is not in '#{local}': run 'git lfs fetch' there"
      end
      server ||= lfs_server(url)
      lfs_download(server, missing, url, dir, wanted)
    end
  end

  def put_lfs(file, oid, size, paths)
    if File.size(file) != size || @host.ask("sha256", { "file" => file }) != oid
      raise NixError, "LFS object #{oid} has other content than its name says"
    end
    paths.each { |path| FileUtils.cp(file, path) }   # PATH keeps its mode
    true
  end

  # where the LFS server of a repository is, and the headers for it
  def lfs_server(url)
    base = url.split("?", 2)[0].delete_suffix("/")
    if base.start_with?("ssh://") || base.start_with?("git+ssh://")
      m = %r{\A(?:git\+)?ssh://([^/:]+)(?::([0-9]+))?/(.*)\z}.match(base)
      raise NixError, "invalid Git URL '#{url}'" unless m && !m[1].start_with?("-") && m[3].match?(%r{\A[A-Za-z0-9~._/@+-]+\z})
      command = ["ssh"]
      command += ["-p", m[2]] if m[2]
      answer = parse_json(run(command + [m[1], "git-lfs-authenticate #{m[3]} download"]), url)
      href = answer["href"]
      raise NixError, "the LFS server of '#{url}' gives no address" unless href
      return { "href" => href, "headers" => headers(answer["header"]) }
    end
    raise NixError, "LFS files of '#{url}' need an HTTP or SSH URL" unless base.match?(%r{\Ahttps?://})
    base += ".git" unless base.end_with?(".git")
    { "href" => base + "/info/lfs", "headers" => [] }
  end

  def parse_json(text, url)
    JSON.parse(text)
  rescue JSON::JSONError => e
    raise NixError, "the LFS server of '#{url}' gives a wrong answer: #{e.message.strip}"
  end

  def headers(set)
    result = []
    (set || {}).each { |name, value| result << "#{name}: #{value}" unless "#{name}#{value}".match?(/[\r\n]/) }
    result
  end

  def request(url, to, post, headers)
    raise NixError, "invalid LFS address '#{url}'" unless url.match?(%r{\Ahttps?://})
    @host.ask("request", { "url" => url, "dest" => to, "post" => post, "headers" => headers })
  end

  def lfs_download(server, objects, url, dir, wanted)
    body = JSON.generate({ "operation" => "download", "transfers" => ["basic"], "hash_algo" => "sha256",
                           "objects" => objects.map { |oid, size| { "oid" => oid, "size" => size } } })
    kind = ["Accept: application/vnd.git-lfs+json", "Content-Type: application/vnd.git-lfs+json"]
    batch = server["href"].delete_suffix("/") + "/objects/batch"
    error = request(batch, "#{dir}/batch", body, kind + server["headers"])
    if error&.include?("401") && server["headers"].empty?   # as Git itself logs in
      login = credentials(server["href"])
      if login
        server["headers"] = [login]
        error = request(batch, "#{dir}/batch", body, kind + server["headers"])
      end
    end
    raise NixError, "cannot get the LFS files of '#{url}': #{error}" if error
    found = {}
    (parse_json(File.read("#{dir}/batch"), url)["objects"] || []).each { |object| found[object["oid"]] = object }
    objects.each do |oid, size|
      object = found[oid] || {}
      get = object["actions"] && object["actions"]["download"]
      unless get
        why = object["error"] ? object["error"]["message"] : "the server does not have it"
        raise NixError, "cannot get LFS object #{oid} of '#{url}': #{why}"
      end
      extra = headers(get["header"])
      # the repository's own login is for its own server only
      extra = server["headers"] if extra.empty? && origin(get["href"]) == origin(server["href"])
      error = request(get["href"], "#{dir}/object", nil, extra)
      raise NixError, "cannot get LFS object #{oid} of '#{url}': #{error}" if error
      put_lfs("#{dir}/object", oid, size, wanted[[oid, size]])
    end
  end

  def origin(url) = url.split("/", 4)[0, 3]

  def credentials(url)
    answer = try(["git", "credential", "fill"], input: "url=#{url}\n\n")
    return nil if answer["status"] != 0
    values = {}
    answer["out"].split("\n").each do |line|
      name, value = line.split("=", 2)
      values[name] = value
    end
    return nil unless values["username"] && values["password"]
    "Authorization: Basic " + ["#{values["username"]}:#{values["password"]}"].pack("m0")
  end
end
