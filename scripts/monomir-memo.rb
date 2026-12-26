# frozen_string_literal: true
require "digest"
require "fileutils"
require "zlib"

# What a build of one dump can take from the build of the dump before it (docs/notes/mrustc-speed.md, "A session's
# memo"). The session's backend worker (scripts/mrustc-backend-session.rb) enables it, learns each dump after the
# build's child has exited, and the next child inherits the state through fork; a build outside a session reads the
# state that the last one left in a file (load_file). Everywhere else `scan` is String#scan and `fetch` runs its block.
#
# scan: a dump after an edit differs from the last one in one region. The matches that end before the first changed
# byte are the old ones; the scan goes on from there, and once it stands past the last changed byte at a position no
# old match runs across, the rest are the old ones too. A match depends on the text it covers and one character on
# either side (no pattern here looks further), so the result is String#scan's.
# fetch: a value computed from a piece of the dump alone, by its text.
# The values are shared with the state: a child may change them, the worker that keeps the state never does.
module MonomirMemo
  Entry = Struct.new(:b, :e, :value)

  @state = nil
  @next = nil
  @current = nil
  @diff = nil
  @used = {}
  CHECK = !ENV["MONOMIR_MEMO_CHECK"].to_s.empty?

  class << self
    def enable
      @state ||= { src: nil, bytes: nil, scans: {}, content: {}, keys: {}, kept: {} } if "".respond_to?(:byteindex)
    end

    def disable
      @state = nil
    end

    def active? = !@state.nil?

    # The state in a file, for a process that the next build starts (scripts/monomir-memo-learn.rb writes it). Its values
    # are what the translator's functions computed from the dump's text (none reads a setting), so it is only for the
    # same scripts and Ruby; with any other, or a file that is damaged, nothing is known.
    def load_file(path)
      return unless @state && File.file?(path)

      data = File.binread(path)
      body = data.byteslice(36..)
      return unless body && data.byteslice(0, 32) == version && data.byteslice(32, 4) == [Zlib.crc32(body)].pack("L<")

      state = Marshal.load(body)
      state[:bytes] = state[:src].b
      @state = state
    rescue StandardError
      nil
    end

    def save_file(path)
      # (each text once: a function's body is a match of two patterns and a key of several tables)
      body = Marshal.dump(shared(@state.merge(bytes: nil)))
      staged = "#{path}.#{Process.pid}"
      FileUtils.mkdir_p(File.dirname(path))
      File.binwrite(staged, version + [Zlib.crc32(body)].pack("L<") + body)
      File.rename(staged, path)
    end

    # The dump of this run: only its own scans are incremental (a pattern is also run over other crates' dumps).
    def begin(src)
      @current = src
      @scan_keys = {}
      @diff = nil
      @used = {}
    end

    # breaker: a character that no match of re contains except as its last one, and after which re matches as it does
    # at the start of a text (`\n` for a pattern of one line that starts with `^`). With one, only the text between
    # the breakers around the changed region is scanned, however far apart the matches are; without one the scan
    # starts at the last match before the region and runs to the first one after it.
    def scan(src, re, breaker = nil)
      return src.scan(re) unless @state && src.equal?(@current)

      entries = breaker ? entries_between(src, re, breaker) : entries_for(src, re)
      return src.scan(re) unless entries

      @next[:scans][re] = entries if @next
      values = entries.map(&:value)
      check("scan #{re.inspect}", values, src.scan(re)) if CHECK
      values
    end

    # A key for `fetch` that stands for all of a scan's result (of this run's dump, with a state): its digest, made once.
    def scan_key(src, re, breaker = nil)
      return nil unless @state && src.equal?(@current)

      @scan_keys[re] ||= begin
        values = scan(src, re, breaker)
        old = @state[:keys][re]
        # (most values are the state's own objects, so this compares pointers)
        key = old && old[0] == values ? old[1] : Digest::SHA256.digest(Marshal.dump(values))
        @next[:keys][re] = [values, key] if @next
        key
      end
    end

    # The block's value for KEY, which is all that it depends on. Unlike the values of `fetch`, which the worker computes
    # when it learns a dump, these are the build's own: it leaves what it used (save_used) and the next state takes that
    # over. The value is shared by the builds to come: it is not to be changed in place. (nil is not kept.)
    def keep(kind, key)
      return yield unless @state

      value = @state[:kept].dig(kind, key)
      if value.nil?
        value = yield
      elsif CHECK
        check("keep #{kind}", value, yield)
      end
      (@used[kind] ||= {})[key] = value unless value.nil?
      value
    end

    # What this build's `keep`s gave, for the process that learns its dump.
    def save_used(path)
      return if @used.empty?

      staged = "#{path}.#{Process.pid}"
      File.binwrite(staged, Marshal.dump(@used))
      File.rename(staged, path)
    rescue SystemCallError, TypeError
      nil
    end

    # That, once: nil when the build has not left it (yet). The state before it is as good for all that did not change.
    def take_used(path)
      used = Marshal.load(File.binread(path))
      File.unlink(path)
      used
    rescue SystemCallError, ArgumentError, TypeError
      nil
    end

    def fetch(kind, key)
      return yield unless @state

      table = @state[:content][kind]
      value = table && table[key]
      if value.nil?
        value = yield
      elsif CHECK
        check("fetch #{kind}", value, yield)
      end
      (@next[:content][kind] ||= {})[key] = value if @next
      value
    end

    # The worker's side: the block runs every scan and fetch of the dump once, and their results become the state, with
    # what the build used of the kept values (take_used).
    def learn(src, used = nil)
      return unless @state

      self.begin(src)
      @next = { src: src, bytes: src.b, scans: {}, content: {}, keys: {}, kept: used || @state[:kept] }
      yield
      @state = @next
    ensure
      @next = nil
      @current = nil
      @diff = nil
    end

    private

    # VALUE with one object for all strings that are equal (Ruby's own, which a Hash takes for its keys as well): Marshal
    # writes it once.
    def shared(value)
      case value
      when String then -value
      when Array then value.map { |item| shared(item) }
      when Entry then Entry.new(value.b, value.e, shared(value.value))
      when Hash then value.to_h { |key, item| [shared(key), shared(item)] }
      else value
      end
    end

    def version
      files = Dir[File.join(__dir__, "monomir-*.rb")].sort.map do |path|
        st = File.stat(path)
        [path, st.ino, st.size, st.mtime.to_r, st.ctime.to_r]
      end
      # (not RUBY_DESCRIPTION: turning YJIT on, as the worker does and monomir-memo-learn.rb does not, adds +YJIT to it)
      Digest::SHA256.digest(Marshal.dump(["memo-3", RUBY_VERSION, RUBY_REVISION, RUBY_PLATFORM, files]))
    end

    def check(what, got, want)
      return if got == want

      warn "monomir-memo: #{what} differs from the plain result"
      exit 70
    end

    # The bytes the dump shares with the state's at its start and at its end.
    def diff(src)
      return @diff if @diff

      a = @state[:bytes]
      b = src.b
      n = [a.bytesize, b.bytesize].min
      pre = 0
      step = 65_536
      while step >= 1
        pre += step while pre + step <= n && a.byteslice(pre, step) == b.byteslice(pre, step)
        step /= 16
      end
      suf = 0
      step = 65_536
      while step >= 1
        while suf + step <= n - pre && a.byteslice(a.bytesize - suf - step, step) == b.byteslice(b.bytesize - suf - step, step)
          suf += step
        end
        step /= 16
      end
      # (whole characters: the positions are given to byteindex)
      pre -= 1 while pre.positive? && (b.getbyte(pre) & 0xC0) == 0x80
      suf -= 1 while suf.positive? && (b.getbyte(b.bytesize - suf) & 0xC0) == 0x80
      @diff = [pre, suf]
    end

    def entries_between(src, re, breaker)
      old = @state[:src] && @state[:scans][re]
      return entries_for(src, re) unless old

      pre, suf = diff(src)
      bytes = src.b
      # s: after the last breaker that is at least two bytes before the change, so that a match that ends there is one
      # of the old ones that end before the change; t: after the first breaker of the shared end
      s = pre >= 2 ? (bytes.rindex(breaker, pre - 2) || -1) + 1 : 0
      tail = bytes.bytesize - suf
      t = bytes.index(breaker, [tail, s].max)
      t = t ? t + 1 : bytes.bytesize
      shift = bytes.bytesize - @state[:bytes].bytesize
      out = []
      i = 0
      while i < old.size && old[i].e <= s
        out << old[i]
        i += 1
      end
      window = src.byteslice(s, t - s)
      pos = 0
      while window.byteindex(re, pos)
        md = Regexp.last_match
        b, e = md.byteoffset(0)
        return nil if e == b

        out << Entry.new(s + b, s + e, md.size > 1 ? md.captures : md[0])
        pos = e
      end
      i += 1 while i < old.size && old[i].b + shift < t
      old[i..].each { |entry| out << Entry.new(entry.b + shift, entry.e + shift, entry.value) }
      out
    end

    def entries_for(src, re)
      old = @state[:src] && @state[:scans][re]
      pre, suf = old ? diff(src) : [0, 0]
      out = []
      pos = 0
      if old
        old.each do |entry|
          break unless entry.e < pre

          out << entry
          pos = entry.e
        end
      end
      shift = old ? src.bytesize - @state[:bytes].bytesize : 0
      tail = src.bytesize - suf   # the first byte of the shared end
      j = out.size                # the next old match to meet
      loop do
        if old && pos > tail
          # The search is in the shared end, a character past its start. The old scan was searching from here too
          # unless one of its matches runs across this position; if none does, its next matches are this scan's.
          j += 1 while j < old.size && old[j].b + shift < pos
          if j.zero? || old[j - 1].e + shift <= pos
            old[j..].each { |entry| out << Entry.new(entry.b + shift, entry.e + shift, entry.value) }
            return out
          end
        end
        break unless src.byteindex(re, pos)

        md = Regexp.last_match
        b, e = md.byteoffset(0)
        # (a pattern that matches the empty string is scanned plainly: where String#scan goes on after one is its own rule)
        return nil if e == b

        out << Entry.new(b, e, md.size > 1 ? md.captures : md[0])
        pos = e
      end
      out
    end
  end
end
