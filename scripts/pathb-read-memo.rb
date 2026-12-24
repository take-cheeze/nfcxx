# frozen_string_literal: true
# The module reader of pathb-ssa-build in a process that outlives a build (the session's backend worker,
# scripts/mrustc-backend-session.rb; docs/notes/mrustc-speed.md, "A session's memo"): the top-level forms of the IR
# that are where they were in the last build's text are that build's forms, and only the text between them is read.
#
# The worker learns a text after the build's child has exited (PathbReadMemo.learn), with the reader itself, one
# top-level form at a time; a child inherits the forms through fork and writes the text it was given for the next
# learning (NFCXX_READ_MEMO_OUT). A child may change the forms it takes; the worker never does.
# The IR is the translator's: every top-level form is balanced, so reading the forms one by one gives what reading
# the text does. PATHB_READ_MEMO_CHECK=1 reads the text plainly as well and stops if the two differ.
module PathbReadMemo
  Piece = Struct.new(:b, :e, :forms)

  @state = nil

  class << self
    attr_reader :state

    def enable
      @state ||= { text: nil, bytes: nil, pieces: [] }
    end

    # The spans of the top-level forms: a form starts at a `(` in the first column and ends before the next one.
    def spans(text)
      starts = [0]
      at = 0
      while (at = text.byteindex("\n(", at))
        starts << at + 1
        at += 2
      end
      starts.each_with_index.map { |b, i| [b, (starts[i + 1] || text.bytesize)] }
    end

    def learn(text)
      return unless @state

      @learning = true
      pieces = spans(text).map { |b, e| Piece.new(b, e, yield(text.byteslice(b, e - b))) }
      @state = { text: text, bytes: text.b, pieces: pieces }
    ensure
      @learning = false
    end

    def learning? = @learning

    def disable
      @state = nil
    end

    # The forms of text: [forms before the changed region, the region's text, forms after it], or nil with no state.
    def split(text)
      old = @state && @state[:text] or return nil
      a = @state[:bytes]
      b = text.b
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
      pieces = @state[:pieces]
      shift = b.bytesize - a.bytesize
      head = []
      from = 0
      i = 0
      # (a piece that ends before the first changed byte: its text and the `(` after it are the old ones)
      while i < pieces.size && pieces[i].e < pre
        head.concat(pieces[i].forms)
        from = pieces[i].e
        i += 1
      end
      tail_start = a.bytesize - suf
      j = pieces.size
      j -= 1 while j > i && pieces[j - 1].b > tail_start
      to = j < pieces.size ? pieces[j].b + shift : b.bytesize
      return nil if to < from

      tail = []
      pieces[j..].each { |piece| tail.concat(piece.forms) }
      [head, text.byteslice(from, to - from), tail]
    end
  end

  def read_forms(text)
    return super unless PathbReadMemo.state && !PathbReadMemo.learning? && text.start_with?("(ir-module ")

    out = ENV["NFCXX_READ_MEMO_OUT"]
    File.binwrite(out, text) unless out.to_s.empty?
    parts = PathbReadMemo.split(text)
    return super unless parts

    begin
      middle = super(parts[1])
    rescue Fail
      # (the changed region is not whole forms: the text is read as one)
      return super
    end
    forms = parts[0] + middle + parts[2]
    if !ENV["PATHB_READ_MEMO_CHECK"].to_s.empty? && forms != super(text)
      warn "pathb-read-memo: the forms differ from the plain reading"
      exit 70
    end
    forms
  end
end
