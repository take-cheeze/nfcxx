#!/usr/bin/env ruby
# Build libcurl with AWS-LC (TLS, and the libcrypto of "nfcxx nix") and nghttp2 (HTTP/2) into build/curl: libcurl.a, libssl.a, libcrypto.a,
# libnghttp2.a, include/ and the licenses. They are built with CMake and the host's C compiler, as AWS-LC has assembly that needs it.
#
# The pins are the SHA-256 of the release archives, checked before use; a mismatch stops the build. AWS-LC is taken from the archive of the Rust
# crate aws-lc-sys, which its authors publish: the sources of the release with that version, without 150 MB of test vectors. The version is in
# aws-lc/include/openssl/base.h there. Move AWS-LC and curl often: they are what reads the answers of servers.
require "digest"
require "fileutils"
require "tmpdir"

$stdout.sync = true
AWS_LC = "5.16.0"
SOURCES = {
  "aws-lc" => ["https://static.crates.io/crates/aws-lc-sys/aws-lc-sys-0.48.0.crate", "82ec955e13eec806cd038e664fd67b891ed5df90d973b525ce6b61464f0e2563"],
  "nghttp2" => ["https://github.com/nghttp2/nghttp2/releases/download/v1.72.0/nghttp2-1.72.0.tar.gz", "443b05d6cae9ffe934257d350c6fb93a68d0a082503f09030a08f4b32d798dcd"],
  "curl" => ["https://github.com/curl/curl/releases/download/curl-8_24_0/curl-8.24.0.tar.gz", "879678355aba249bff88332d297dae28c606dbd435720faa52d166c2abf15ef4"],
}.freeze
# HTTP(S), FTP and files only, and nothing that would need another library of the host
CURL_OFF = %w[DICT GOPHER IMAP IPFS LDAP LDAPS MQTT POP3 RTSP SMB SMTP TELNET TFTP WEBSOCKETS ALTSVC HSTS COOKIES DOH].map { |x| "-DCURL_DISABLE_#{x}=ON" } +
           %w[CURL_USE_LIBPSL CURL_USE_LIBSSH2 CURL_USE_GSSAPI USE_LIBIDN2 CURL_ZLIB CURL_BROTLI CURL_ZSTD ENABLE_CURL_MANUAL BUILD_CURL_EXE BUILD_LIBCURL_DOCS
              BUILD_MISC_DOCS BUILD_EXAMPLES].map { |x| "-D#{x}=OFF" }

def run!(log, *cmd)
  system(*cmd, out: log, err: log) or abort "setup-curl: failed: #{cmd.join(" ")}\n#{File.read(log).lines.last(30).join}"
end

root = File.expand_path("..", __dir__)
dest = "#{root}/build/curl"
kept = "#{root}/build/curl-src"
FileUtils.mkdir_p(kept)

Dir.mktmpdir do |tmp|
  src = {}
  # threads: the archives at the same time, then the two libraries that curl needs
  fetch = lambda do |name, url, want|
    file = "#{kept}/#{File.basename(url)}"
    unless File.file?(file) && Digest::SHA256.file(file).hexdigest == want
      run!("#{tmp}/#{name}.log", "curl", "-fsSL", "--retry", "3", url, "-o", "#{tmp}/#{name}.tar.gz")
      got = Digest::SHA256.file("#{tmp}/#{name}.tar.gz").hexdigest
      abort "setup-curl: #{url} has sha256 #{got}, expected #{want}" unless got == want
      FileUtils.mv("#{tmp}/#{name}.tar.gz", file)
    end
    FileUtils.mkdir_p("#{tmp}/src/#{name}")
    run!("#{tmp}/#{name}.log", "tar", "-xzf", file, "-C", "#{tmp}/src/#{name}", "--strip-components=1", "--no-same-owner")
    src[name] = "#{tmp}/src/#{name}"
  end
  SOURCES.map { |name, (url, want)| Thread.new { fetch.call(name, url, want) } }.each(&:join)
  src["aws-lc"] += "/aws-lc"
  abort "setup-curl: the AWS-LC of the archive is not #{AWS_LC}" unless File.read("#{src["aws-lc"]}/include/openssl/base.h").include?("VERSION_NUMBER_STRING \"#{AWS_LC}\"")

  inst = "#{tmp}/inst"
  build = lambda do |name, *flags|
    log = "#{tmp}/#{name}.log"
    run!(log, "cmake", "-S", src[name], "-B", "#{tmp}/#{name}", "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_SHARED_LIBS=OFF", "-DBUILD_TESTING=OFF",
         "-DCMAKE_INSTALL_PREFIX=#{inst}", "-DCMAKE_INSTALL_LIBDIR=lib", "-DCMAKE_POLICY_DEFAULT_CMP0074=NEW", *flags)
    run!(log, "ninja", "-C", "#{tmp}/#{name}", "install")
  end
  [["aws-lc", "-DBUILD_TOOL=OFF", "-DDISABLE_GO=ON", "-DDISABLE_PERL=ON", "-DENABLE_SOURCE_MODIFICATION=OFF"],
   ["nghttp2", "-DENABLE_LIB_ONLY=ON", "-DBUILD_STATIC_LIBS=ON"]].map { |x| Thread.new { build.call(*x) } }.each(&:join)
  build.call("curl", "-DCURL_USE_OPENSSL=ON", "-DOPENSSL_ROOT_DIR=#{inst}", "-DOPENSSL_USE_STATIC_LIBS=ON", "-DUSE_NGHTTP2=ON", "-DNGHTTP2_INCLUDE_DIR=#{inst}/include",
             "-DNGHTTP2_LIBRARY=#{inst}/lib/libnghttp2.a", "-DCMAKE_C_FLAGS=-DNGHTTP2_STATICLIB", "-DCURL_CA_BUNDLE=none", "-DCURL_CA_PATH=none", *CURL_OFF)
  config = Dir["#{tmp}/curl/lib/curl_config.h"].first or abort "setup-curl: curl has no curl_config.h"
  %w[USE_OPENSSL USE_NGHTTP2].each { |x| abort "setup-curl: curl was configured without #{x}" unless File.read(config).match?(/^#define #{x} 1/) }

  FileUtils.rm_rf(dest)
  FileUtils.mkdir_p(dest)
  FileUtils.cp(%w[curl ssl crypto nghttp2].map { |x| "#{inst}/lib/lib#{x}.a" }, dest)
  FileUtils.cp_r("#{inst}/include", dest)
  FileUtils.cp("#{src["aws-lc"]}/LICENSE", "#{dest}/LICENSE.aws-lc")
  FileUtils.cp("#{src["nghttp2"]}/COPYING", "#{dest}/LICENSE.nghttp2")
  FileUtils.cp("#{src["curl"]}/COPYING", "#{dest}/LICENSE.curl")
  File.write("#{dest}/MANIFEST", SOURCES.map { |name, (url, sum)| "#{name}: #{url}\nsha256: #{sum}\n" }.join)
end
puts "built #{dest} (#{SOURCES.values.map { |u, _| File.basename(u).sub(/\.(tar\.gz|crate)\z/, "") }.join(", ")})"
