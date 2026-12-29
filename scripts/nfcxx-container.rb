# "nfcxx container [OPTION]... COMMAND...": runs a command in an arm64 Linux VM of Apple's container tool, from an Apple
# silicon Mac, with the current directory mounted at the same path (docs/notes/container.md). Loaded by ./nfcxx.
require "digest"
require "fileutils"
require "rbconfig"
require "shellwords"
require "tmpdir"
require_relative "nfcxx-container-mux"

USAGE = <<~TEXT
  usage: nfcxx container [OPTION]... [--] COMMAND [ARG]...
         nfcxx container [OPTION]... nix ARGS...   (nfcxx nix in the VM; the other old Nix commands too)
    --x11             windows through XQuartz
    --wayland         windows through waypipe and Cocoa-Way (or the compositor in WAYLAND_DISPLAY)
    --cpus N          processors of the VM (default 4)
    --memory SIZE     memory of the VM (default 8G)
    -v HOST:PATH      mount another directory
    --rebuild         build the image again
TEXT

NIX_COMMANDS = %w[nix nix-shell nix-build nix-instantiate nix-store nix-prefetch-url nix-collect-garbage nix-hash
                  nix-copy-closure nix-daemon nix-env nix-channel].freeze

def fail_with(message)
  abort "nfcxx container: #{message}"
end

def quiet(*command)
  system(*command, out: File::NULL, err: File::NULL)
end

def wait_for(what, seconds = 30)
  (seconds * 10).times do
    value = yield
    return value if value
    sleep 0.1
  end
  fail_with "timed out waiting for #{what}"
end

def listening?(path)
  UNIXSocket.new(path).close
  true
rescue SystemCallError
  false
end

options = { cpus: "4", memory: "8G", volumes: [] }
args = ARGV.drop(1)
while args.first&.start_with?("-")
  case (arg = args.shift)
  when "--" then break
  when "--x11" then options[:x11] = true
  when "--wayland" then options[:wayland] = true
  when "--rebuild" then options[:rebuild] = true
  when "--cpus", "--memory", "-v"
    value = args.shift or fail_with("#{arg} needs a value")
    arg == "-v" ? options[:volumes] << value : options[arg.delete_prefix("--").to_sym] = value
  when "-h", "--help"
    puts USAGE
    exit
  else
    fail_with "unknown option #{arg}\n#{USAGE}"
  end
end
abort USAGE if args.empty?

fail_with "this needs an Apple silicon Mac" unless RUBY_PLATFORM.match?(/arm64.*darwin|aarch64.*darwin/)
fail_with "install Apple's container tool (https://github.com/apple/container)" unless quiet("container", "--version")
fail_with "start the service first: container system start" unless quiet("container", "system", "status")

root = File.expand_path("..", __dir__)
cwd = Dir.pwd
fail_with "run it from a directory other than /, which would be mounted whole" if cwd == "/"

containerfile = File.join(__dir__, "nfcxx-container.dockerfile")
image = "nfcxx-run:#{Digest::SHA256.file(containerfile).hexdigest[0, 12]}"
if options[:rebuild] || !quiet("container", "image", "inspect", image)
  warn "nfcxx container: building the image #{image}"
  Dir.mktmpdir("nfcxx-image") do |context|
    system("container", "build", "-t", image, "-f", containerfile, context, out: :err) or fail_with("cannot build the image")
  end
end

mounts = ["-v", "#{cwd}:#{cwd}"]
# the relay script and nfcxx itself are read from the tree
mounts += ["-v", "#{root}:#{root}:ro"] unless root == cwd || root.start_with?("#{cwd}/")
env = []
command = args.dup
if NIX_COMMANDS.include?(command[0]) || command[0] == "nfcxx"
  nix = command[0] != "nfcxx"
  command = [File.join(root, "nfcxx"), *(nix ? command : command.drop(1))]
  if nix
    # The store and the Linux build of tools/nix live on volumes: the Mac's build/ stays as it is. A volume is a disk, so
    # one VM at a time can have it.
    FileUtils.mkdir_p(File.join(root, "build"))
    { "nfcxx-nix" => "/nix-data", "nfcxx-nix-build" => File.join(root, "build") }.each do |volume, path|
      quiet("container", "volume", "inspect", volume) || quiet("container", "volume", "create", volume) or
        fail_with("cannot create the volume #{volume}")
      mounts += ["-v", "#{volume}:#{path}"]
    end
    env += ["-e", "NFCXX_NIX_STORE=/nix-data/store", "-e", "XDG_CACHE_HOME=/nix-data/cache"]
    # A flake in a git repository is read through git: from below the top, and in a worktree (whose .git is elsewhere),
    # git needs directories outside the current one. They are writable: Nix writes a new flake.lock at the top and adds
    # it to the index, and a git flake ignores a file the index does not have.
    git = IO.popen(%w[git rev-parse --path-format=absolute --show-toplevel --git-common-dir], err: File::NULL, &:read)
    git.lines(chomp: true).each do |dir|
      mounts += ["-v", "#{dir}:#{dir}"] unless "#{dir}/".start_with?("#{cwd}/") || "#{root}/".start_with?("#{dir}/")
    end
  end
end
options[:volumes].each { |v| mounts += ["-v", v] }

name = "nfcxx-run-#{Process.pid}"
relays = []
helpers = []
tmp = Dir.mktmpdir("nfcxx-c")
status = 1

relay = lambda do |inside, outside|
  io = IO.popen(["container", "exec", "-i", name, "ruby", File.join(__dir__, "nfcxx-container-mux.rb"), inside], "r+b")
  relays << io
  NfcxxMux.connect(outside, io, io)
end

%w[TERM HUP].each { |signal| trap(signal) { exit 1 } }

begin
  system("container", "run", "-d", "--progress", "none", "--name", name, "--cpus", options[:cpus], "--memory", options[:memory], *mounts,
         image, "sleep", "infinity", out: File::NULL) or fail_with("cannot start the VM")

  if options[:x11]
    xauth = "/opt/X11/bin/xauth"
    fail_with "--x11 needs XQuartz (brew install --cask xquartz)" unless File.executable?(xauth)
    number = ENV["DISPLAY"].to_s[/:(\d+)(\.\d+)?\z/, 1] || "0"
    socket = "/tmp/.X11-unix/X#{number}"
    unless listening?(socket)
      # launchd starts XQuartz's server at the first connection to the socket DISPLAY names; opening the app alone does not
      display = ENV["DISPLAY"].to_s
      display = IO.popen(%w[launchctl getenv DISPLAY], &:read).strip if display.empty?
      display.start_with?("/") ? listening?(display) : system("open", "-a", "XQuartz")
      wait_for("XQuartz") { listening?(socket) }
    end
    # XQuartz's cookie for this display, for any host name, in the VM's memory only (as "ssh -X" hands it over)
    cookie = wait_for("XQuartz's cookie") do
      lines = IO.popen([xauth, "nlist", ":#{number}"], err: File::NULL, &:read).lines
      lines.map { |line| "ffff#{line[4..]}" }.join unless lines.empty?
    end
    IO.popen(["container", "exec", "-i", name, "xauth", "-q", "-f", "/dev/shm/xauth", "nmerge", "-"], "w",
             err: File::NULL) { |io| io.write(cookie) }
    fail_with "cannot give the VM XQuartz's cookie" unless $?.success?
    relay.call("/tmp/.X11-unix/X#{number}", socket)
    env += ["-e", "DISPLAY=:#{number}", "-e", "XAUTHORITY=/dev/shm/xauth"]
  end

  if options[:wayland]
    fail_with "--wayland needs waypipe (brew install J-x-Z/tap/waypipe-darwin)" unless quiet("waypipe", "--version")
    runtime = ENV["XDG_RUNTIME_DIR"]
    display = ENV["WAYLAND_DISPLAY"]
    unless runtime && display
      runtime = File.join(Dir.tmpdir, "cocoa-way")
      find = -> { Dir[File.join(runtime, "wayland-*")].find { |path| File.socket?(path) && listening?(path) } }
      unless (found = find.call)
        fail_with "--wayland needs Cocoa-Way (brew install J-x-Z/tap/cocoa-way)" unless quiet("cocoa-way", "--version")
        warn "nfcxx container: starting Cocoa-Way (it stays in the menu bar)"
        Process.detach(Process.spawn("cocoa-way", pgroup: true, in: File::NULL, out: File::NULL, err: File::NULL))
        found = wait_for("Cocoa-Way") { find.call }
      end
      display = File.basename(found)
    end
    # Both ends name the compression: their versions differ in the default.
    client = File.join(tmp, "waypipe.sock")
    helpers << Process.spawn({ "XDG_RUNTIME_DIR" => runtime, "WAYLAND_DISPLAY" => display },
                             "waypipe", "--compress", "lz4", "--socket", client, "client")
    wait_for("waypipe") { File.socket?(client) }
    relay.call("/tmp/waypipe.sock", client)
    env += ["-e", "XDG_RUNTIME_DIR=/tmp/xdg"]
    system("container", "exec", name, "mkdir", "-p", "-m", "700", "/tmp/xdg") or fail_with("cannot make /tmp/xdg")
    command = ["waypipe", "--compress", "lz4", "--socket", "/tmp/waypipe.sock", "server", "--", *command]
  end

  tty = $stdin.tty? && $stdout.tty? ? ["-t"] : []
  env += ["-e", "TERM=#{ENV['TERM']}"] if ENV["TERM"] && !tty.empty?
  system("container", "exec", "-i", *tty, "-w", cwd, *env, name, *command)
  status = $?.exitstatus || 1
rescue Interrupt
  status = 130
ensure
  quiet("container", "delete", "--force", name)
  relays.each { |io| io.close unless io.closed? }
  helpers.each do |pid|
    Process.kill(:TERM, pid)
    Process.wait(pid)
  rescue SystemCallError
    # it has already ended
  end
  FileUtils.remove_entry(tmp)
end
exit status
