# Lock files (docs/notes/nix.md, "Flakes"): which content each input of a flake, and each input of those, stands for. A part of
# scripts/nfcxx-nix-helper.rb. nfcnix evaluates each flake.nix (readFlake in tools/nix/flake.cpp).
require "json"
require_relative "nfcxx-nix-host"
require_relative "nfcxx-nix-ref"
require_relative "nfcxx-nix-fetch"

# An input as a flake.nix has it: REF, or FOLLOWS (the path of another input from the root), and what it overrides below itself
class NixFlakeInput
  attr_accessor :ref, :flake, :follows, :overrides

  def initialize(ref, flake = true, follows = nil, overrides = {})
    @ref = ref
    @flake = flake
    @follows = follows
    @overrides = overrides
  end
end

# A locked input. INPUTS: for each name another node, or an Array, the path of the input that it follows. PARENT: for a relative
# path input, the path of the input that it is relative to.
class NixLockNode
  attr_accessor :locked, :original, :flake, :parent
  attr_reader :inputs

  def initialize
    @locked = nil
    @original = nil
    @flake = true
    @parent = nil
    @inputs = {}
  end

  def names = @inputs.keys.sort
end

module NixLockFile
  module_function

  # the root node of the lock file with this TEXT
  def parse(text)
    begin
      data = JSON.parse(text)
    rescue JSON::JSONError => e
      raise NixError, "cannot read the lock file: #{e.message.strip}"
    end
    version = data["version"]
    unless version.is_a?(Integer) && version >= 5 && version <= 7
      raise NixError, "lock file has unsupported version #{version || "(none)"}"
    end
    raise NixError, "lock file has no nodes" unless data["nodes"].is_a?(Hash)
    node(data["nodes"], data["root"], {})
  end

  def node(nodes, key, made)
    return made[key] if made.key?(key)
    data = nodes[key]
    raise NixError, "lock file references missing node '#{key}'" unless data
    result = NixLockNode.new
    made[key] = result
    result.locked = data["locked"]
    result.original = data["original"]
    result.flake = false if data["flake"] == false
    result.parent = data["parent"]
    (data["inputs"] || {}).each { |name, to| result.inputs[name] = to.is_a?(Array) ? to : node(nodes, to, made) }
    result
  end

  def to_h(root)
    nodes = {}
    key = add(root, "root", nodes, {}.compare_by_identity)
    { "nodes" => nodes, "root" => key, "version" => 7 }
  end

  # adds NODE under KEY or the next free one like it: the key
  def add(node, key, nodes, keys)
    return keys[node] if keys.key?(node)
    wanted = key
    number = 1
    while nodes.key?(key)
      number += 1
      key = "#{wanted}_#{number}"
    end
    keys[node] = key
    data = {}
    nodes[key] = data
    unless node.inputs.empty?
      inputs = {}
      node.names.each { |name| inputs[name] = node.inputs[name].is_a?(Array) ? node.inputs[name] : add(node.inputs[name], name, nodes, keys) }
      data["inputs"] = inputs
    end
    if node.locked
      data["locked"] = node.locked
      data["original"] = node.original
      data["flake"] = false unless node.flake
      data["parent"] = node.parent if node.parent
    end
    key
  end

  def describe(node, prefix, result)
    node.names.each do |name|
      path = prefix.empty? ? name : "#{prefix}/#{name}"
      to = node.inputs[name]
      if to.is_a?(Array) then result[path] = "follows '#{to.join("/")}'"
      else
        time = to.locked["lastModified"]
        result[path] = "'#{NixRef.show(to.locked)}'#{time ? Time.at(time).utc.strftime(" (%Y-%m-%d)") : ""}"
        describe(to, path, result)
      end
    end
    result
  end

  # what changed, for people
  def difference(old, new)
    was = describe(old, "", {})
    now = describe(new, "", {})
    text = ""
    now.keys.sort.each do |path|
      if !was.key?(path) then text += "• Added input '#{path}':\n    #{now[path]}\n"
      elsif was[path] != now[path] then text += "• Updated input '#{path}':\n    #{was[path]}\n  → #{now[path]}\n"
      end
    end
    was.keys.sort.each { |path| text += "• Removed input '#{path}'\n" unless now.key?(path) }
    text
  end
end

# the source of an input that is kept as it was locked: fetched only when something below needs it
class NixLater
  def initialize(fetcher, locked)
    @fetcher = fetcher
    @locked = locked
  end

  def path = @fetcher.fetch(@locked).path
end

class NixLocker
  # FLAGS: update, write, recreate, commit, strict (a lock file that cannot be written is an error); updates, the paths of inputs to update; overrides, [path, reference] pairs, whose
  # relative paths are from base; reference and output, lock files to read and write in place of the flake's, or ""
  def initialize(host, fetcher, flags)
    @host = host
    @fetcher = fetcher
    @flags = flags
    @updates = flags["updates"]
    @cli = {}
    flags["overrides"].each { |path, ref| @cli[path] = NixRef.parse(ref, flags["base"], true) }
    @overrides = {}
    @used = {}
  end

  # the flake that INPUT names, its inputs locked, and its lock file written when that is asked for
  def lock(input)
    raise NixError, "'--commit-lock-file' and '--output-lock-file' are incompatible" if @flags["commit"] && !@flags["output"].empty?
    source = @fetcher.fetch(input)
    dir = input["dir"] || ""
    dir = source.locked["dir"] || "" if dir.empty?
    flake = @host.ask("readFlake", { "original" => input, "path" => source.path, "dir" => dir, "root" => true })
    source = with_self(source, input, flake["self"])
    file = @flags["reference"]
    file = "#{source.path}/#{dir.empty? ? "" : dir + "/"}flake.lock" if file.empty?
    old = NixUtil.exists?(file) ? NixLockFile.parse(File.read(file)) : NixLockNode.new
    root = NixLockNode.new
    # updating everything forgets this lock file, but not those of the inputs
    compute(inputs_of(flake["inputs"], []), root, [], @flags["recreate"] ? NixLockNode.new : old, [], source, dir, false)
    @overrides.keys.sort.each do |path|
      next if @used.key?(path)
      NixUtil.warning("input '#{path[0...-1].join("/")}' has an override for a non-existent input '#{path[-1]}'")
    end
    after = NixLockFile.to_h(root)
    changed = NixLockFile.to_h(old) != after
    if changed && !@flags["update"]
      raise NixError, "flake '#{NixRef.show(input)}' requires lock file changes but they're not allowed due to '--no-update-lock-file'"
    end
    open = @flags["write"] && changed && !@host.ask("allowDirtyLocks") ? unlocked(root) : nil
    if open
      text = "ot writing lock file of flake '#{NixRef.show(input)}' because it has an unlocked input ('#{open}')"
      raise NixError, "N#{text}. Use '--allow-dirty-locks' to allow this anyway." if @flags["strict"]
      NixUtil.warning("n#{text}")
    elsif !@flags["output"].empty? && @flags["write"] then NixUtil.write_whole(@flags["output"], NixUtil.pretty(after) + "\n")
    elsif changed && write(input, dir, after, NixLockFile.difference(old, root))
      source = with_self(@fetcher.fetch(input, true), input, flake["self"])   # it now has the new lock file
    end
    { "source" => source.to_h, "dir" => dir, "description" => flake["description"], "lock" => after }
  end

  private

  # SOURCE again with what the flake says about its own fetching (inputs.self), which wins over what the reference INPUT says.
  # LIMITED: for the fetcher.
  def with_self(source, input, own, limited = false)
    return source if own.empty? || source.locked["type"] != "git"
    NixGit.check_options(own)
    changed = own.keys.any? { |key| (source.locked[key] == true) != own[key] }
    again = source.locked["rev"] ? source.locked.dup : @fetcher.resolve(input, limited).dup   # without a commit it is the work tree
    again.delete("narHash")
    own.each { |key, value| again[key] = value }
    return @fetcher.fetch(again, true) if changed
    own.each { |key, value| source.locked[key] = value }
    source
  end

  # the first input below NODE that is an uncommitted work tree, or nil: nobody else could get it
  def unlocked(node)
    node.names.each do |name|
      child = node.inputs[name]
      next if child.is_a?(Array)
      locked = child.locked
      return NixRef.show(locked) if locked && %w[git hg].include?(locked["type"]) && !locked["rev"]
      found = unlocked(child)
      return found if found
    end
    nil
  end

  # whether the lock file was written
  def write(input, dir, lock, difference)
    # where the flake is on disk, if it is
    at = @fetcher.resolve(input)
    base = nil
    if at["type"] == "path" then base = at["path"]
    elsif (at["type"] == "git" || at["type"] == "hg") && at["url"].start_with?("file://") && !at["rev"] && !at["ref"]
      base = NixUtil.percent_decode(at["url"].delete_prefix("file://"))
    end
    if !@flags["write"] || base.nil? || base.start_with?("/nix/store/")
      text = "not writing the modified lock file of '#{NixRef.show(input)}':\n#{difference.strip}"
      if difference.empty? then nil
      elsif @flags["write"] then NixUtil.warning(text)
      elsif @flags["verbose"] then NixUtil.log(text)
      end
      return false
    end
    file = NixUtil.canon_path("#{base}/#{dir}/flake.lock")
    had = NixUtil.exists?(file)
    NixUtil.write_whole(file, NixUtil.pretty(lock) + "\n")
    NixUtil.warning("#{had ? "updating" : "creating"} lock file '#{file}':\n#{difference.strip}")
    name = dir.empty? ? "flake.lock" : "#{dir}/flake.lock"
    summary = @flags["summary"].empty? ? "flake.lock: #{had ? "Update" : "Add"}" : @flags["summary"]
    message = "#{summary}\n\nFlake lock file updates:\n\n#{difference}"
    @fetcher.hg_add(base, name, @flags["commit"] ? message : nil) if at["type"] == "hg"
    if at["type"] == "git"   # an untracked file would not be part of the flake
      @fetcher.try(["git", "-C", base, "add", "--intent-to-add", "--force", "--", name])
      if @flags["commit"]
        @fetcher.run(["git", "-C", base, "commit", "--quiet", "--message", message, "--", name])
      end
    end
    true
  end

  # The inputs that nfcnix read from a flake.nix. PREFIX: where that flake is in the tree of inputs: a "follows" is from there.
  def inputs_of(data, prefix)
    result = {}
    data.each do |name, input|
      ref = input["url"] ? NixRef.parse(input["url"], "/", false, input["flake"] != false) : input["ref"]
      follows = input["follows"] && prefix + input["follows"].split("/").reject(&:empty?)
      result[name] = NixFlakeInput.new(ref, input["flake"], follows, inputs_of(input["inputs"], prefix))
    end
    result
  end

  def read_flake(ref, source, dir, path)
    flake = @host.ask("readFlake", { "original" => ref, "path" => source.path, "dir" => dir, "root" => false })
    [inputs_of(flake["inputs"], path), flake["self"]]
  end

  # an outer flake's override is there first and wins
  def add_overrides(input, path)
    input.overrides.keys.sort.each do |name|
      over = input.overrides[name]
      at = path + [name]
      @overrides[at] = over if (over.ref || over.follows) && !@overrides.key?(at)
      add_overrides(over, at)
    end
  end

  def below?(path, other) = other.size > path.size && other[0, path.size] == path

  # Locks the INPUTS of one flake, which is at PREFIX with its files in SOURCE and DIR, into NODE. OLD: the node to take locks
  # from, or nil; its "follows" are from OLD_PREFIX. TRUST: INPUTS are OLD's own, so what is below them is as it was too.
  def compute(inputs, node, prefix, old, old_prefix, source, dir, trust)
    inputs.keys.sort.each { |name| add_overrides(inputs[name], prefix + [name]) }
    wants = {}
    inputs.keys.sort.each do |name|
      input = inputs[name]
      path = prefix + [name]
      ref = input.ref
      follows = input.follows
      over = @overrides[path]
      if over
        @used[path] = true
        ref = over.ref
        follows = over.follows
      end
      if follows && @cli.key?(path)
        ref = @cli[path]
        follows = nil
      end
      if follows
        node.inputs[name] = follows
        next
      end
      wanted = NixFlakeInput.new(ref || NixRef.indirect(name), input.flake, nil, (over || input).overrides)
      child = NixLockNode.new
      node.inputs[name] = child
      child.flake = wanted.flake
      child.original = wanted.ref
      # an override is written in the root flake in practice: its relative path is from there
      child.parent = over ? [] : prefix if relative?(ref_of(wanted, path))
      wants[name] = wanted
    end
    fetch_early(wants, node, prefix, old)
    wants.each do |name, wanted|
      path = prefix + [name]
      begin
        lock_one(name, wanted, node.inputs[name], path, old, old_prefix, source, dir, trust)
      rescue NixError => e
        e.trace << "while updating the flake input '#{path.join("/")}'"
        raise e
      end
    end
  end

  # what to fetch for INPUT: the lock file still says what the flake.nix has when the command line overrides it
  def ref_of(input, path) = @cli[path] || input.ref

  def relative?(ref) = ref["type"] == "path" && !(ref["path"] || "").start_with?("/")

  def sub_dir(dir, path) = NixUtil.canon_path("/#{dir}/#{path}")[1..]

  # the lock of the input NAME at PATH that stays as it is, or nil
  def kept_lock(name, input, child, path, old)
    return nil if old.nil? || @updates.include?(path) || @cli.key?(path)
    was = old.inputs[name]
    return nil if was.nil? || was.is_a?(Array)
    was.original == input.ref && was.flake == input.flake && was.parent == child.parent ? was : nil
  end

  # starts the downloads of the inputs of one flake that are to be locked anew, so that they run at the same time
  def fetch_early(inputs, node, prefix, old)
    return unless @flags["update"]
    refs = []
    inputs.each do |name, input|
      path = prefix + [name]
      next if relative?(ref_of(input, path)) || kept_lock(name, input, node.inputs[name], path, old)
      begin
        refs << @fetcher.resolve(ref_of(input, path), !@cli.key?(path))
      rescue NixError
        next   # said when it is its turn
      end
    end
    @fetcher.early(refs) if refs.size > 1
  end

  def lock_one(name, input, child, path, old, old_prefix, source, dir, trust)
    was = kept_lock(name, input, child, path, old)
    ref = ref_of(input, path)
    relative = relative?(ref)
    if was
      child.locked = was.locked
      # its own inputs are as the lock file says, unless one below is to be updated or was a "follows" that is gone
      kept = kept_inputs(input, path, was, old_prefix, trust)
      return unless input.flake
      from = relative ? source : NixLater.new(@fetcher, child.locked)
      at = relative ? sub_dir(dir, child.locked["path"]) : child.locked["dir"] || ""
      return compute(kept || read_flake(input.ref, from, at, path)[0], child, path, was, old_prefix, from, at, !kept.nil?)
    end
    unless @flags["update"]
      raise NixError, "cannot update unlocked flake input '#{path.join("/")}' because --no-update-lock-file was given"
    end
    limited = !@cli.key?(path)   # what the command line names may be in the user's registry
    from = relative ? source : @fetcher.fetch(ref, false, false, limited)
    child.locked = relative ? ref : from.locked
    return unless input.flake
    at = relative ? sub_dir(dir, ref["path"] || "") : from.locked["dir"] || ""
    inputs, own = read_flake(ref, from, at, path)
    unless relative || own.empty?
      from = with_self(from, ref, own, limited)
      child.locked = from.locked
    end
    # its own lock file says what it was made with
    file = "#{from.path}/#{at.empty? ? "" : at + "/"}flake.lock"
    own = NixUtil.exists?(file) ? NixLockFile.parse(File.read(file)) : NixLockNode.new
    compute(inputs, child, path, own, path, from, at, false)
  end

  # the inputs of WAS, a locked input at PATH, or nil when its flake.nix has to be read again
  def kept_inputs(input, path, was, old_prefix, trust)
    return nil if @updates.any? { |other| below?(path, other) } || @cli.keys.any? { |other| below?(path, other) }
    result = {}
    was.names.each do |name|
      to = was.inputs[name]
      if to.is_a?(Array)
        follows = old_prefix + to
        over = @overrides[path + [name]]
        own = input.overrides[name]
        still = (over && over.follows) || (own && own.follows)
        # a "follows" that the input's own flake.nix has points into that input
        return nil unless trust || still || below?(path, follows)
        result[name] = NixFlakeInput.new(nil, true, follows)
      else result[name] = NixFlakeInput.new(to.original, to.flake)
      end
    end
    result
  end
end
