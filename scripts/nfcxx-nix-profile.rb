# "nfcxx nix profile" (docs/notes/nix.md): what adds, removes, upgrades and shows packages. A part of scripts/nfcxx-nix-helper.rb. A
# profile is a store path of links with a manifest in Nix's format (version 3). Its generations, and the scripts for its commands, are
# nfcnix's (tools/nix/profile.cpp), which also holds the profile's lock. The requests to nfcnix (tools/nix/main.cpp):
#   profileInfo      current, the number of the generation in use (0: none), path, its store path (or ""), and generations: number,
#                    time and path of each
#   profileMatch     the names that the regular expression matches
#   profileBuild     items, installables as text (upgrade: false) or as {url, attrPath, outputs} (upgrade: true), are evaluated
#                    and built; the answer has storePaths, outputs, priority, name and, for a flake's, originalUrl, url and
#                    attrPath of each
#   profileInstall   moves the tree at path, whose references are refs, into the store; the answer is its store path
#   profileSwitch    makes that store path the current generation
#   profileOldManifest   name and path of each package of a profile that nix-env made
require "fileutils"
require "json"
require_relative "nfcxx-nix-host"

class NixProfile
  STORE = "/nix/store/"
  # what a profile does not take from its packages
  SKIPPED = ["/nix-support", "/propagated-build-inputs", "/log", "/manifest.json", "/manifest.nix"].freeze

  # a package's file or directory, and its priority (the lowest wins)
  class Tree
    attr_reader :path, :priority

    def initialize(path, priority)
      @path = path
      @priority = priority
    end
  end

  # ARGS, the command line: sub, names, regex, all, json, pretty, priority, and tmp, a directory that nfcnix removes
  def initialize(host, args)
    @host = host
    @args = args
  end

  def run
    command
    nil
  end

  private

  def command
    case @args["sub"]
    when "add", "install" then add
    when "remove" then remove
    when "upgrade" then upgrade
    when "list" then list
    when "history" then history
    else raise NixError, "supported 'nix profile' subcommands: add (install), remove, upgrade, list, history, rollback, wipe-history"
    end
  end

  def log(text) = NixUtil.log(text)

  def warning(text) = NixUtil.warning(text)

  # --- manifests ---

  def empty_manifest = { "elements" => {}, "version" => 3 }

  def manifest_of(path)
    return empty_manifest if path.empty?
    return old_manifest(path) unless File.exist?("#{path}/manifest.json")
    manifest = JSON.parse(File.read("#{path}/manifest.json"))
    manifest = empty_manifest unless manifest.is_a?(Hash)
    raise NixError, "the profile '#{path}' has a manifest of an unsupported version" unless manifest["version"] == 3
    manifest
  end

  # what nix-env left; the profile is one of "nix profile" from the next change on
  def old_manifest(path)
    elements = {}
    @host.ask("profileOldManifest", { "path" => path }).each do |package|
      element = { "active" => true, "priority" => 5, "storePaths" => [package["path"]] }
      elements[element_name(package["name"], element, elements)] = element
    end
    { "elements" => elements, "version" => 3 }
  end

  def current_manifest = manifest_of(@host.ask("profileInfo", {})["path"])

  # the manifest's bytes decide the store path
  def sorted(value) = NixUtil.sorted(value)

  # --- the tree of links ---

  def real_path(path)
    File.realpath(path)
  rescue SystemCallError
    path
  end

  def skipped?(rel)
    SKIPPED.include?(rel) || rel.end_with?("/info/dir") || rel.end_with?("/perllocal.pod")
  end

  # Links DEST to what TREES have in common places: a directory of one tree is one link.
  def merge(trees, dest, rel)
    found = {}
    trees.each do |tree|
      Dir.children(tree.path).each do |name|
        next if skipped?("#{rel}/#{name}")
        found[name] = [] unless found.key?(name)
        found[name] << Tree.new("#{tree.path}/#{name}", tree.priority)
      end
    end
    FileUtils.mkdir_p(dest)
    found.keys.sort.each { |name| merge_name(found[name], "#{dest}/#{name}", "#{rel}/#{name}", rel.empty?) }
  end

  def merge_name(candidates, dest, rel, top)
    best = candidates[0]
    candidates.each { |tree| best = tree if tree.priority < best.priority }
    directory = File.directory?(best.path)
    same = []   # what is of another kind loses, as a file of lower priority does
    candidates.each do |tree|
      if directory && File.directory?(tree.path)
        same << tree
      elsif tree.path != best.path && tree.priority == best.priority && real_path(tree.path) != real_path(best.path)
        raise NixError, "two packages of the profile have the file '#{rel.delete_prefix("/")}':\n" \
                            "         #{best.path}\n         #{tree.path}\n" \
                            "       Install one of them with another '--priority' (the lowest number wins; the default is 5), or remove one."
      end
    end
    if directory && (same.size > 1 || top) then merge(same, dest, rel)
    else File.symlink(best.path, dest)
    end
  end

  def store_path(path)
    raise NixError, "path '#{path}' is not in the Nix store" unless path.start_with?(STORE)
    STORE + path.delete_prefix(STORE).split("/")[0]
  end

  # the store path of the profile that MANIFEST describes
  def build(manifest)
    priorities = {}
    refs = {}
    elements = sorted(manifest["elements"])
    elements.each_value do |element|
      element["storePaths"].each do |path|
        refs[path] = true
        priorities[path] = element["priority"] if element["active"] && !priorities.key?(path)
      end
    end
    # the packages that a package wants installed with it lose against all others
    extra = 1000
    queue = priorities.keys
    until queue.empty?
      file = "#{queue.shift}/nix-support/propagated-user-env-packages"
      next unless File.exist?(file)
      File.read(file).split.each do |word|
        path = store_path(word)
        next if priorities.key?(path)
        priorities[path] = extra
        extra += 1
        refs[path] = true
        queue << path
      end
    end
    trees = []
    priorities.each { |path, priority| trees << Tree.new(path, priority) if File.directory?(path) }
    dest = "#{@args["tmp"]}/profile"
    merge(trees, dest, "")
    File.write("#{dest}/manifest.json", JSON.generate(sorted(manifest)))
    @host.ask("profileInstall", { "path" => dest, "refs" => refs.keys })
  end

  def new_generation(manifest)
    @host.ask("profileSwitch", { "path" => build(manifest) })
  end

  # --- elements ---

  def describe(name, element)
    element["originalUrl"] ? "#{element["originalUrl"]}##{element["attrPath"]}" : name
  end

  def same_package?(one, other)
    return one["storePaths"] == other["storePaths"] unless one["originalUrl"]
    describe("", one) == describe("", other) && one["outputs"] == other["outputs"]
  end

  # a store path's name without the directory and the hash
  def store_name(path) = File.basename(path)[33..]

  def element_name(name, element, elements)
    if name.empty? || name == "default"
      first = element["storePaths"][0]
      name = first ? store_name(first) : "package"
    end
    result = name
    number = 0
    while elements.key?(result)
      number += 1
      result = "#{name}-#{number}"
    end
    result
  end

  def fill(element, built)
    element["storePaths"] = built["storePaths"]
    ["originalUrl", "url", "attrPath"].each { |key| element[key] = built[key] if built[key] }
  end

  def versions(element)
    return "∅" if element.nil?
    element["storePaths"].map { |path|
      name = store_name(path)
      at = name.index(/-[0-9]/)
      at ? name[(at + 1)..] : name
    }.uniq.sort.join(", ")
  end

  # --- the subcommands ---

  def add
    manifest = current_manifest
    elements = manifest["elements"]
    changed = false
    @host.ask("profileBuild", { "upgrade" => false, "items" => @args["names"] }).each do |built|
      element = { "active" => true, "priority" => @args["priority"] || built["priority"] }
      element["outputs"] = built["outputs"] if built["originalUrl"]
      fill(element, built)
      twin = elements.keys.sort.find { |name| same_package?(element, elements[name]) }
      if twin
        warning("'#{twin}' is already added")
      else
        elements[element_name(built["name"], element, elements)] = element
        changed = true
      end
    end
    new_generation(manifest) if changed
  end

  # the installed packages that the command line names, or nil when there are none
  def selected(elements)
    sub = @args["sub"]
    given = @args["names"]
    if given.empty? && @args["regex"].empty? && !@args["all"]
      raise NixError, "'nix profile #{sub}' needs the names of packages (see 'nix profile list'), '--regex' or '--all'"
    end
    names = @args["all"] ? elements.keys.sort : []
    given.each do |name|
      if elements.key?(name) then names << name
      else warning("Package name '#{name}' does not match any packages in the profile.")
      end
    end
    @args["regex"].each do |regex|
      matched = @host.ask("profileMatch", { "regex" => regex, "names" => elements.keys.sort })
      warning("Regex '#{regex}' does not match any packages in the profile.") if matched.empty?
      matched.each { |name| names << name }
    end
    return names.uniq unless names.empty?
    warning("No packages to #{sub}. Use 'nix profile list' to see the current profile.")
    nil
  end

  def remove
    manifest = current_manifest
    elements = manifest["elements"]
    names = selected(elements)
    return if names.nil?
    names.each do |name|
      log("removing '#{describe(name, elements[name])}'")
      elements.delete(name)
    end
    new_generation(manifest)
  end

  def upgrade
    manifest = current_manifest
    elements = manifest["elements"]
    names = selected(elements)
    return if names.nil?
    names = names.select do |name|
      flake = elements[name].key?("originalUrl")
      warning("'#{name}' was not installed from a flake and cannot be upgraded") unless flake
      flake
    end
    unless names.empty?
      items = names.map do |name|
        element = elements[name]
        { "url" => element["originalUrl"], "attrPath" => element["attrPath"], "outputs" => element["outputs"] }
      end
      built = @host.ask("profileBuild", { "upgrade" => true, "items" => items })
      names.each_with_index do |name, i|
        element = elements[name]
        paths = element["storePaths"]
        before = versions(element)
        what = describe(name, element)
        fill(element, built[i])
        log("upgrading '#{what}': #{before} -> #{versions(element)}") unless paths == element["storePaths"]
      end
    end
    new_generation(manifest)
  end

  def list
    manifest = sorted(current_manifest)
    return puts(@args["pretty"] ? NixUtil.pretty(manifest) : JSON.generate(manifest)) if @args["json"]
    first = true
    manifest["elements"].each do |name, element|
      puts unless first
      first = false
      puts "Name:               #{name}"
      if element["originalUrl"]
        puts "Flake attribute:    #{element["attrPath"]}"
        puts "Original flake URL: #{element["originalUrl"]}"
        puts "Locked flake URL:   #{element["url"]}"
      end
      puts "Store paths:        #{element["storePaths"].join(" ")}"
    end
  end

  def history
    before = {}
    last = 0
    info = @host.ask("profileInfo", {})
    now = info["current"]
    info["generations"].each do |generation|
      number = generation["number"]
      elements = manifest_of(generation["path"])["elements"]
      puts if last > 0
      day = Time.at(generation["time"]).strftime("%Y-%m-%d")
      puts "Version #{number} (#{day})#{last > 0 ? " <- #{last}" : ""}#{number == now ? " (current)" : ""}:"
      changed = (before.keys + elements.keys).uniq.sort.reject do |name|
        before.key?(name) && elements.key?(name) && before[name]["storePaths"] == elements[name]["storePaths"]
      end
      changed.each do |name|
        puts "  #{describe(name, elements[name] || before[name])}: #{versions(before[name])} -> #{versions(elements[name])}"
      end
      puts "  No changes." if changed.empty?
      before = elements
      last = number
    end
  end
end
