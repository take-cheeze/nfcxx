# Flake references (docs/notes/nix.md, "Flakes"): text such as github:owner/repo?dir=x, and the attributes that Nix keeps for one,
# {"type" => "github", "owner" => ...}. A part of scripts/nfcxx-nix-helper.rb.
require "json"
require_relative "nfcxx-nix-host"

module NixRef
  ARCHIVES = %w[.zip .tar .tgz .tar.gz .tar.xz .tar.bz2 .tar.zst .tbz2 .txz .tzst].freeze
  FORGES = %w[github gitlab sourcehut].freeze
  COMMON = %w[dir narHash rev ref revCount lastModified].freeze
  GIT = %w[submodules shallow allRefs lfs exportIgnore verifyCommit keytype publicKey publicKeys].freeze
  HG = %w[dir rev ref].freeze
  NUMBERS = %w[revCount lastModified].freeze
  FLAGS = %w[submodules shallow allRefs lfs exportIgnore verifyCommit].freeze
  SHOWN = %w[submodules shallow lfs exportIgnore verifyCommit].freeze
  KEY_TYPE = "ssh-ed25519"
  ID = %r{\A([a-zA-Z][a-zA-Z0-9_-]*)(?:/([a-zA-Z0-9@][a-zA-Z0-9_.@/+-]*))?\z}

  module_function

  def rev?(text) = (text.length == 40 || text.length == 64) && text.match?(/\A[0-9a-f]+\z/)

  def archive?(url)
    path = url.split("?", 2)[0] || ""
    ARCHIVES.any? { |ending| path.end_with?(ending) }
  end

  def indirect(id) = { "type" => "indirect", "id" => id }

  # a string attribute that must be there
  def need(input, key)
    value = input[key]
    raise NixError, "attribute '#{key}' is missing or not a string" unless value.is_a?(String)
    value
  end

  # a reference without "flake:": ID, ID/REF, ID/REV or ID/REF/REV
  def id_attrs(text)
    m = ID.match(text)
    return nil unless m
    input = indirect(m[1])
    rest = m[2]
    return input unless rest
    at = rest.rindex("/")
    if at && rev?(rest[(at + 1)..])
      input["ref"] = rest[0, at]
      input["rev"] = rest[(at + 1)..]
    else input[rev?(rest) ? "rev" : "ref"] = rest
    end
    input
  end

  def query(text)
    result = {}
    text.split("&").each do |part|
      at = part.index("=")
      result[NixUtil.percent_decode(part[0, at])] = NixUtil.percent_decode(part[(at + 1)..]) if at
    end
    result
  end

  def add_query(input, values, known, ref)
    values.keys.sort.each do |key|
      raise NixError, "flake reference '#{ref}' has the unsupported parameter '#{key}'" unless known.include?(key)
      value = values[key]
      if NUMBERS.include?(key)
        raise NixError, "flake reference '#{ref}' has the parameter '#{key}', which is not a number" unless value.match?(/\A-?[0-9]{1,18}\z/)
        input[key] = value.to_i
      elsif FLAGS.include?(key) then input[key] = value == "1" || value == "true"
      else input[key] = value
      end
    end
    input
  end

  # The attributes of REF. A relative path is one from BASE ("" when there can be none). SEARCH: a path is one that the user
  # gave: the flake is there or in a directory above, and in a Git repository it is the repository's. FLAKE: false for an input
  # that is none: then a plain URL is one of a file, unless it ends as an archive's does.
  def parse(ref, base, search, flake = true)
    at = ref.index("?")
    unless at
      input = id_attrs(ref)
      return input if input
    end
    body = at ? ref[0, at] : ref
    values = at ? query(ref[(at + 1)..]) : {}
    colon = body.index(":")
    scheme = colon ? body[0, colon] : ""
    scheme = "" unless scheme.match?(/\A[a-z0-9+.-]+\z/)
    rest = colon ? body[(colon + 1)..] : ""
    if scheme == "flake"
      input = id_attrs(rest)
      raise NixError, "'#{ref}' is not a valid flake reference" unless input
      return add_query(input, values, COMMON, ref)
    end
    return forge(ref, scheme, rest, values) if FORGES.include?(scheme)
    return git(ref, scheme == "git" ? body : body[4..], values, base) if scheme == "git" || scheme.start_with?("git+")
    return hg(ref, body[3..], values, base) if %w[hg+http hg+https hg+ssh hg+file].include?(scheme)
    if scheme.start_with?("tarball+") || scheme.start_with?("file+") || %w[http https file].include?(scheme)
      return download(ref, scheme, body, values, flake)
    end
    if scheme == "path"
      path = NixUtil.percent_decode(rest.start_with?("//") ? rest[2..] : rest)
      path = NixUtil.canon_path("#{base}/#{path}") if search && !path.start_with?("/")
      return add_query({ "type" => "path", "path" => path }, values, COMMON, ref)
    end
    if !scheme.empty? && (body.index("/") || body.length) > colon
      raise NixError, "'#{ref}' is not a supported flake reference: unknown type '#{scheme}'"
    end
    path = NixUtil.percent_decode(body.empty? ? "." : body)
    if base.empty? || !(path.start_with?("/") || path.start_with?("."))
      raise NixError, "'#{ref}' is not a valid flake reference"
    end
    return add_query({ "type" => "path", "path" => path }, values, COMMON, ref) unless search
    local(ref, NixUtil.canon_path(path.start_with?("/") ? path : "#{base}/#{path}"), values)
  end

  def forge(ref, scheme, rest, values)
    parts = rest.split("/", -1)
    if parts.size < 2 || parts[0].empty? || parts[1].empty?
      raise NixError, "'#{ref}' is not a valid flake reference: expected '#{scheme}:OWNER/REPO'"
    end
    input = { "type" => scheme, "owner" => NixUtil.percent_decode(parts[0]), "repo" => NixUtil.percent_decode(parts[1]) }
    if parts.size > 2
      which = NixUtil.percent_decode(parts[2..].join("/"))
      input[rev?(which) ? "rev" : "ref"] = which
    end
    add_query(input, values, COMMON + ["host"], ref)
    if input["ref"] && input["rev"]
      raise NixError, "flake reference '#{ref}' contains both a commit hash and a branch/tag name"
    end
    input
  end

  def git(ref, url, values, base) = repository("git", url, values, base, COMMON + GIT, ref)

  def hg(ref, url, values, base) = repository("hg", url, values, base, HG, ref)

  # KNOWN: the parameters that are attributes; others are the URL's
  def repository(type, url, values, base, known, ref)
    if url.start_with?("file:") && !url.start_with?("file:///")
      path = url.delete_prefix("file:").delete_prefix("//")
      url = "file://" + NixUtil.canon_path("#{base}/#{path}")
    end
    own = {}
    values.keys.sort.each do |key|
      if known.include?(key) then own[key] = values[key]
      else url += "#{url.include?("?") ? "&" : "?"}#{key}=#{NixUtil.percent_encode(values[key], "/:")}"
      end
    end
    add_query({ "type" => type, "url" => url }, own, known, ref)
  end

  def download(ref, scheme, body, values, flake)
    tarball = scheme.start_with?("tarball+")
    file = scheme.start_with?("file+")
    url = tarball || file ? body[(body.index("+") + 1)..] : body
    type = tarball || (!file && (flake || archive?(url))) ? "tarball" : "file"
    known = {}
    rest = []
    values.keys.sort.each do |key|
      if COMMON.include?(key) || key == "name" then known[key] = values[key]
      else rest << "#{NixUtil.percent_encode(key)}=#{NixUtil.percent_encode(values[key], "/:")}"
      end
    end
    url += "?" + rest.join("&") unless rest.empty?
    add_query({ "type" => type, "url" => url }, known, COMMON + ["name"], ref)
  end

  def local(ref, path, values)
    raise NixError, "path '#{path}' is not a flake (because it's not a directory)" unless File.directory?(path)
    dir = path
    until NixUtil.exists?("#{dir}/flake.nix")
      if dir == "/" || NixUtil.exists?("#{dir}/.git")
        raise NixError, "path '#{path}' is not part of a flake (neither it nor its parent directories contain a 'flake.nix' file)"
      end
      dir = File.dirname(dir)
    end
    top = dir
    until NixUtil.exists?("#{top}/.git")
      return add_query({ "type" => "path", "path" => dir }, values, COMMON, ref) if top == "/"
      top = File.dirname(top)
    end
    input = { "type" => "git", "url" => "file://" + NixUtil.percent_encode(top, "/") }
    input["dir"] = dir[(top == "/" ? 1 : top.length + 1)..] unless dir == top
    add_query(input, values, COMMON + GIT, ref)
  end

  # the keys that can sign a commit of a Git input: [{type, key}]
  def public_keys(input)
    keys = []
    if input["publicKeys"]
      begin
        keys = JSON.parse(input["publicKeys"])
      rescue JSON::JSONError
        keys = nil
      end
      unless keys.is_a?(Array) && keys.all? { |key| key.is_a?(Hash) && key["key"].is_a?(String) }
        raise NixError, "input attribute 'publicKeys' is not a list of public keys"
      end
    end
    keys += [{ "type" => input["keytype"] || KEY_TYPE, "key" => input["publicKey"] }] if input["publicKey"]
    keys
  end

  def git_values(input, values)
    %w[ref rev].each { |key| values[key] = input[key] if input[key] }
    SHOWN.each { |key| values[key] = "1" if input[key] == true }
    keys = public_keys(input)
    if keys.size == 1
      values["keytype"] = keys[0]["type"] || KEY_TYPE
      values["publicKey"] = keys[0]["key"]
    elsif keys.size > 1
      values["publicKeys"] = JSON.generate(keys.map { |key| { "key" => key["key"], "type" => key["type"] || KEY_TYPE } })
    end
  end

  # the text of a reference
  def show(input)
    type = input["type"] || ""
    values = {}
    at = ""
    %w[ref rev].each { |key| at += "/#{input[key]}" if input[key] }
    if type == "indirect" then text = "flake:#{need(input, "id")}#{at}"
    elsif FORGES.include?(type)
      text = "#{type}:#{NixUtil.percent_encode(need(input, "owner"), "~")}/#{need(input, "repo")}#{at}"
      values["host"] = input["host"] if input["host"]
    elsif type == "path" then text = "path:" + NixUtil.percent_encode(need(input, "path"), "/")
    else
      url = input["url"] || ""
      text = url
      text = "git+" + url if type == "git" && !url.start_with?("git:")
      git_values(input, values) if type == "git"
      text = "hg+" + url if type == "hg"
      %w[ref rev].each { |key| values[key] = input[key] if input[key] } if type == "hg"
    end
    values["dir"] = input["dir"] if input["dir"]
    %w[rev revCount lastModified].each { |key| values[key] = input[key].to_s if input[key] } if type == "path"
    values["narHash"] = input["narHash"] if input["narHash"] && !%w[git hg indirect].include?(type)
    values.keys.sort.each do |key|
      text += "#{text.include?("?") ? "&" : "?"}#{key}=#{NixUtil.percent_encode(values[key], "/:")}"
    end
    text
  end
end
