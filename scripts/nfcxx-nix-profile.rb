# "nfcxx nix profile" (docs/notes/nix.md): the packages installed for the commands of a normal shell. build/nfcnix starts this
# program in its namespace, where /nix is the private store, through scripts/nfcxx-nix-profile, which takes the native build
# (NfcxxMrbbc::HELPER_LIST) when it is fresh. nfcnix keeps the Nix language, the builds and the store's database, and answers
# over two pipes, one JSON object a line (serveProfile in tools/nix/main.cpp):
#   nfcnix's first line   the command line: sub, names, all, json, dryRun, priority, to, olderThan; store (the host directory),
#                         tool (nfcnix itself), tmp (a directory that nfcnix removes)
#   {"op":"build"}        items, installables as text (upgrade: false) or as {url, attrPath, outputs} (upgrade: true), are
#                         evaluated and built; the answer's items have storePaths, outputs, priority, name and, for a flake's,
#                         originalUrl, url and attrPath
#   {"op":"install"}      moves the tree at path, whose references are refs, into the store; the answer has its store path
# When nfcnix fails it reports the error itself and closes the pipes: this program then ends quietly.
# A profile is a store path of links with a manifest in Nix's format (version 3), and its commands are scripts in STORE/bin.
require "fileutils"
require "json"

class ProfileError < StandardError; end
class HostGone < StandardError; end

class NixHost
  def initialize(input, output)
    @input = input
    @output = output
  end

  def read
    line = @input.gets
    raise HostGone, "nfcnix has ended" if line.nil?
    JSON.parse(line)
  end

  def ask(request)
    @output.write(JSON.generate(request) + "\n")
    @output.flush
    read
  end
end

class NixProfile
  DIR = "/nix/var/nix/profiles"
  LINK = "/nix/var/nix/profiles/profile"
  STORE = "/nix/store/"
  MARK = "# Written by \"nfcxx nix profile\", which also removes it.\n"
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

  def initialize(host, args)
    @host = host
    @args = args
    @store = args["store"]
  end

  def run
    case @args["sub"]
    when "add", "install" then add
    when "remove" then remove
    when "upgrade" then upgrade
    when "list" then list
    when "history" then history
    when "rollback" then rollback
    when "wipe-history" then wipe_history
    else raise ProfileError, "supported 'nix profile' subcommands: add (install), remove, upgrade, list, history, rollback, wipe-history"
    end
  end

  private

  def log(text)
    $stderr.write(text + "\n")
  end

  def warning(text)
    log("warning: " + text)
  end

  # --- generations: profile-N-link for each, and profile, which links to the current one ---

  def generation_of(link)
    m = /\Aprofile-([0-9]{1,8})-link\z/.match(link)
    m ? m[1].to_i : 0
  end

  def generation_link(number) = "#{DIR}/profile-#{number}-link"

  # the numbers of the generations in order
  def generations
    Dir.children(DIR).map { |name| generation_of(name) }.select { |number| number > 0 }.sort
  end

  def current
    File.symlink?(LINK) ? generation_of(File.readlink(LINK)) : 0
  end

  def empty_manifest = { "elements" => {}, "version" => 3 }

  def manifest_of(path)
    manifest = JSON.parse(File.read("#{path}/manifest.json"))
    manifest = empty_manifest unless manifest.is_a?(Hash)
    raise ProfileError, "the profile '#{path}' has a manifest of an unsupported version" unless manifest["version"] == 3
    manifest
  end

  def current_manifest
    number = current
    number == 0 ? empty_manifest : manifest_of(File.readlink(generation_link(number)))
  end

  # keys in order, as Nix writes them: the manifest's bytes decide the store path
  def sorted(value)
    case value
    when Hash
      result = {}
      value.keys.sort.each { |key| result[key] = sorted(value[key]) }
      result
    when Array then value.map { |item| sorted(item) }
    else value
    end
  end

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
        raise ProfileError, "two packages of the profile have the file '#{rel.delete_prefix("/")}':\n" \
                            "         #{best.path}\n         #{tree.path}\n" \
                            "       Install one of them with another '--priority' (the lowest number wins; the default is 5), or remove one."
      end
    end
    if directory && (same.size > 1 || top) then merge(same, dest, rel)
    else File.symlink(best.path, dest)
    end
  end

  def store_path(path)
    raise ProfileError, "path '#{path}' is not in the Nix store" unless path.start_with?(STORE)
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
    @host.ask({ "op" => "install", "path" => dest, "refs" => refs.keys })["path"]
  end

  # --- the commands: the programs name /nix/store, which only the namespace has, so each gets a script that enters it ---

  def quote(text) = "'" + text.gsub("'") { "'\\''" } + "'"

  def commands
    wanted = {}
    bin = "#{LINK}/bin"
    return wanted unless current > 0 && File.directory?(bin)
    Dir.children(bin).sort.each do |name|
      path = "#{bin}/#{name}"
      next unless File.file?(path) && File.executable?(path)
      wanted[name] = "#!/bin/sh\n#{MARK}exec #{quote(@args["tool"])} --store #{quote(@store)} enter -- #{quote(path)} \"$@\"\n"
    end
    wanted
  end

  def write_commands
    dir = "#{@store}/bin"
    FileUtils.mkdir_p(dir)
    wanted = commands
    Dir.children(dir).sort.each do |name|
      path = "#{dir}/#{name}"
      if File.symlink?(path) || !File.file?(path) || !File.binread(path).include?(MARK)
        warning("'#{path}' is not a file of 'nfcxx nix profile'; it is left as it is") if wanted.delete(name)
      elsif !wanted.key?(name)
        File.delete(path)
      end
    end
    wanted.each do |name, text|
      path = "#{dir}/#{name}"
      next if File.exist?(path) && File.binread(path) == text.b
      tmp = "#{dir}/.tmp-#{Process.pid}"
      File.write(tmp, text)
      File.chmod(0o755, tmp)
      File.rename(tmp, path)
    end
  end

  def switch_to(number)
    tmp = "#{DIR}/.tmp-#{Process.pid}"
    FileUtils.rm_f(tmp)
    File.symlink(File.basename(generation_link(number)), tmp)
    File.rename(tmp, LINK)
    write_commands
  end

  def new_generation(manifest)
    path = build(manifest)
    number = current
    unless number > 0 && File.readlink(generation_link(number)) == path
      number = (generations.last || 0) + 1
      File.symlink(path, generation_link(number))
    end
    switch_to(number)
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
    @host.ask({ "op" => "build", "upgrade" => false, "items" => @args["names"] })["items"].each do |built|
      element = { "active" => true, "priority" => @args["priority"] || built["priority"], "outputs" => built["outputs"] }
      fill(element, built)
      twin = elements.keys.sort.find { |name| same_package?(element, elements[name]) }
      if twin
        warning("'#{twin}' is already added")
      else
        elements[element_name(built["name"], element, elements)] = element
        changed = true
      end
    end
    changed ? new_generation(manifest) : write_commands
    bin = "#{@store}/bin"
    return if (ENV["PATH"] || "").split(":").include?(bin)
    log("the commands of the profile are in '#{bin}'; to have them on your PATH, add this to your shell's start file:\n" \
        "  export PATH=#{quote(bin)}:$PATH")
  end

  # the installed packages that the command line names, or nil when there are none
  def selected(elements)
    sub = @args["sub"]
    given = @args["names"]
    if given.empty? && !@args["all"]
      raise ProfileError, "'nix profile #{sub}' needs the names of packages (see 'nix profile list') or '--all'"
    end
    names = @args["all"] ? elements.keys.sort : []
    given.each do |name|
      if elements.key?(name) then names << name
      else warning("Package name '#{name}' does not match any packages in the profile.")
      end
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
      built = @host.ask({ "op" => "build", "upgrade" => true, "items" => items })["items"]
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
    return puts(JSON.generate(manifest)) if @args["json"]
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
    now = current
    generations.each do |number|
      link = generation_link(number)
      elements = manifest_of(File.readlink(link))["elements"]
      puts if last > 0
      day = File.lstat(link).mtime.strftime("%Y-%m-%d")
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

  def rollback
    all = generations
    now = current
    to = @args["to"]
    if to
      raise ProfileError, "the profile has no version #{to}" unless all.include?(to)
    else
      to = all.select { |number| number < now }.last
      raise ProfileError, "the profile has no version before the current one (#{now})" if to.nil?
    end
    log("switching profile from version #{now} to #{to}")
    switch_to(to)
  end

  def wipe_history
    limit = nil
    unless @args["olderThan"].empty?
      days = /\A([0-9]{1,6})d\z/.match(@args["olderThan"])
      raise ProfileError, "invalid number of days '#{@args["olderThan"]}': expected a form such as '30d'" unless days
      limit = Time.now.to_i - days[1].to_i * 86_400
    end
    now = current
    generations.each do |number|
      link = generation_link(number)
      next if number == now || (limit && File.lstat(link).mtime.to_i > limit)
      log("#{@args["dryRun"] ? "would remove" : "removing"} profile version #{number}")
      File.delete(link) unless @args["dryRun"]
    end
  end
end

begin
  abort "nfcxx-nix-profile: 'nfcxx nix profile' starts this program" unless ARGV.size == 2
  host = NixHost.new(IO.for_fd(ARGV[0].to_i, "r"), IO.for_fd(ARGV[1].to_i, "w"))
  args = host.read
  FileUtils.mkdir_p(NixProfile::DIR)
  File.open("#{NixProfile::DIR}/profile.lock", File::RDWR | File::CREAT, 0o600) do |lock|
    lock.flock(File::LOCK_EX)
    NixProfile.new(host, args).run
  end
rescue HostGone, Interrupt
  exit 1
rescue ProfileError, JSON::JSONError, SystemCallError => e
  $stdout.flush
  $stderr.write("error: #{e.message}\n")
  exit 1
end
