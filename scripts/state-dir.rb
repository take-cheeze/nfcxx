# frozen_string_literal: true

# Where the scripts that build a file on first use (scripts/pathb-ldrt.rb, scripts/ehshim.rb) write it: the tree's build/NAME, or,
# when the tree cannot be written (an installed copy, a Nix store path), a directory of the user's (docs/notes/reproducible.md).
module StateDir
  module_function

  # ROOT/build/NAME when it can be written, else BASE/<ROOT's path>/NAME, made here. BASE is the first that can be written of
  # NFCXX_STATE_DIR, XDG_CACHE_HOME/nfcxx, HOME/.cache/nfcxx and TMPDIR/nfcxx-UID (/tmp's without TMPDIR).
  def for(root, name)
    own = "#{root}/build/#{name}"
    return own if writable?(own)

    tree = root.tr("/", "+")
    bases.each do |base, shared|
      dir = usable(base, "#{tree}/#{name}", shared)
      return dir if dir
    end
    warn "nfcxx: neither #{own} nor a directory of the user's can be written; set NFCXX_STATE_DIR"
    exit 1
  end

  # an existing directory, or one whose nearest existing parent takes it (test -w: the compiled helpers have no File.writable?)
  def writable?(dir)
    dir = File.dirname(dir) until File.exist?(dir)
    File.directory?(dir) && system("test", "-w", dir)
  end

  def value(name)
    v = ENV[name].to_s
    v.start_with?("/") ? v : nil
  end

  # [directory, whether other users can write its parent]
  def bases
    list = []
    list << [value("NFCXX_STATE_DIR"), false] if value("NFCXX_STATE_DIR")
    list << ["#{value("XDG_CACHE_HOME")}/nfcxx", false] if value("XDG_CACHE_HOME") && File.directory?(value("XDG_CACHE_HOME"))
    list << ["#{value("HOME")}/.cache/nfcxx", false] if value("HOME") && File.directory?(value("HOME"))   # (never made: Nix's is a name with no directory)
    list << ["#{value("TMPDIR") || "/tmp"}/nfcxx-#{Process.euid}", true]
    list
  end

  # BASE/SUB, made when it is not there, or nil. In a directory that others can write, BASE must be a directory of this user's
  # that nobody else can write: the link takes libraries from it.
  def usable(base, sub, shared)
    return nil unless writable?(base)

    if shared
      begin
        Dir.mkdir(base, 0o700)
      rescue Errno::EEXIST
        nil
      end
      st = File.lstat(base)
      return nil unless st.directory? && st.uid == Process.euid && (st.mode & 0o022).zero?
    end
    require "fileutils"
    FileUtils.mkdir_p("#{base}/#{sub}")
    "#{base}/#{sub}"
  rescue SystemCallError
    nil
  end
end
