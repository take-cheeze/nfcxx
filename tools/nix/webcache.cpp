// Binary caches by curl: file://, http(s):// and s3://. An S3 bucket is a web server whose requests are signed (AWS Signature Version 4,
// by curl's --aws-sigv4). The secret key goes to curl on its standard input only: it is in no argument, file, message or store path.
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <mutex>
#include <regex>

#include "remote.hpp"
#include "storecmd.hpp"

Str curlLine(const Str &option, const Str &value) {
  for (unsigned char c : value)
    if (c < 32) throw Error("invalid character in a URL or a credential");
  return option + " = \"" + replaceAll(replaceAll(value, "\\", "\\\\"), "\"", "\\\"") + "\"\n";
}

namespace {
// --- credentials ---
struct AwsKeys {
  Str id, secret, token;
};
// the settings of PROFILE in the user's two files; those of "credentials" count more
StrMap awsProfile(const Str &profile, bool *found) {
  StrMap r;
  Str dir = getEnv("HOME") + "/.aws/";
  for (bool config : {true, false}) {
    Str f = config ? getEnv("AWS_CONFIG_FILE", dir + "config") : getEnv("AWS_SHARED_CREDENTIALS_FILE", dir + "credentials");
    if (access(f.c_str(), R_OK) != 0) continue;
    bool in = false;
    for (auto &l : splitStr(readFile(f), '\n')) {
      Str t = trim(l);
      if (t.empty() || t[0] == '#' || t[0] == ';') continue;
      if (t[0] == '[') {
        auto w = words(t.substr(1, t.find(']') == Str::npos ? Str::npos : t.find(']') - 1));
        if (config && w.size() == 2 && w[0] == "profile") w.erase(w.begin());
        in = w.size() == 1 && w[0] == profile;
        *found |= in;
      } else if (size_t e = t.find('='); in && e != Str::npos && !isspace((unsigned char)l[0])) r[trim(t.substr(0, e))] = trim(t.substr(e + 1));
    }
  }
  return r;
}
AwsKeys awsKeys(Str profile) {
  AwsKeys k;
  bool named = !profile.empty();
  if (!named) {
    k = {getEnv("AWS_ACCESS_KEY_ID"), getEnv("AWS_SECRET_ACCESS_KEY"), getEnv("AWS_SESSION_TOKEN")};
    if (!k.id.empty() && !k.secret.empty()) return k;
    if (!k.id.empty() || !k.secret.empty()) throw Error("only one of AWS_ACCESS_KEY_ID and AWS_SECRET_ACCESS_KEY is set");
    profile = getEnv("AWS_PROFILE");
    named = !profile.empty();
    if (!named) profile = "default";
  }
  bool found = false;
  StrMap p = awsProfile(profile, &found);
  if (named && !found) throw Error("there is no AWS profile '" + profile + "' in ~/.aws/credentials or ~/.aws/config");
  k = {p["aws_access_key_id"], p["aws_secret_access_key"], p["aws_session_token"]};
  if (!k.id.empty() && !k.secret.empty()) return k;
  if (Str c = p["credential_process"]; !c.empty()) {
    auto r = hostTry({"sh", "-c", c});   // its output is secret: not shown
    Json j;
    try {
      if (!r.status) j = Json::parse(r.out);
    } catch (Error &) {
    }
    k = {j.strOr("AccessKeyId", ""), j.strOr("SecretAccessKey", ""), j.strOr("SessionToken", "")};
    if (k.id.empty() || k.secret.empty()) throw Error("the 'credential_process' of the AWS profile '" + profile + "' gave no credentials");
    return k;
  }
  for (auto *x : {"role_arn", "sso_session", "sso_start_url", "web_identity_token_file", "login_session"})
    if (!p[x].empty()) throw Error("the AWS profile '" + profile + "' gets its credentials by '" + x +
        "', which nfcxx nix does not do: put them in the environment (aws configure export-credentials --format env)");
  if (named || !k.id.empty() || !k.secret.empty()) throw Error("the AWS profile '" + profile + "' has no access key");
  for (auto *x : {"AWS_WEB_IDENTITY_TOKEN_FILE", "AWS_CONTAINER_CREDENTIALS_RELATIVE_URI", "AWS_CONTAINER_CREDENTIALS_FULL_URI"})
    if (!getEnv(x).empty()) warnMsg(Str("the credentials that ") + x + " stands for are not used: nfcxx nix reads AWS_ACCESS_KEY_ID and ~/.aws only");
  return {};
}

WebCache s3Cache(const UriParts &u, StrMap *rest) {
  auto fits = [](const Str &s, const char *more) {
    return !s.empty() && s[0] != '-' && s[0] != '.' &&
           std::all_of(s.begin(), s.end(), [&](unsigned char c) { return isalnum(c) || strchr(more, c); });
  };
  Str bucket = u.base.substr(5), region = "us-east-1", scheme = "https", endpoint, profile, style = "auto";
  while (!bucket.empty() && bucket.back() == '/') bucket.pop_back();
  if (!fits(bucket, "-._")) throw Error("bad bucket name in '" + u.base + "': an S3 cache is s3://BUCKET");
  for (auto &[k, v] : u.params) {
    if (k == "region") region = v;
    else if (k == "scheme") scheme = v;
    else if (k == "endpoint") endpoint = v;
    else if (k == "profile") profile = v;
    else if (k == "addressing-style") style = v;
    else if (k == "priority" || k == "want-mass-query" || k == "path-info-cache-size") continue;   // these change no result
    else if (rest) (*rest)[k] = v;
    else throw Error("parameter '" + k + "' of '" + u.base + "' is not supported here (only region, profile, endpoint, scheme and addressing-style)");
  }
  if (!fits(region, "-")) throw Error("bad region '" + region + "' of '" + u.base + "'");
  if (size_t p = endpoint.find("://"); p != Str::npos) scheme = endpoint.substr(0, p), endpoint = endpoint.substr(p + 3);
  while (!endpoint.empty() && endpoint.back() == '/') endpoint.pop_back();
  if (scheme != "https" && scheme != "http") throw Error("bad scheme '" + scheme + "' of '" + u.base + "'");
  if (!endpoint.empty() && !fits(endpoint, "-.:")) throw Error("bad endpoint '" + endpoint + "' of '" + u.base + "'");
  bool dots = bucket.find('.') != Str::npos;
  if (style != "auto" && style != "path" && style != "virtual") throw Error("bad addressing-style '" + style + "' of '" + u.base + "'");
  if (style == "virtual" && dots) throw Error("the bucket name of '" + u.base + "' has dots, so 'addressing-style=virtual' is not possible");
  bool path = style == "path" || (style == "auto" && (dots || !endpoint.empty()));
  if (endpoint.empty()) endpoint = "s3." + region + ".amazonaws.com" + (startsWith(region, "cn-") ? ".cn" : "");
  WebCache c;
  c.name = u.base, c.s3 = true;
  c.base = scheme + "://" + (path ? endpoint + "/" + bucket : bucket + "." + endpoint);
  // a redirect is an error (another region's bucket, mostly): the session's token would go along to any server
  c.args = {"--location", "--max-redirs", "0"};
  AwsKeys k = awsKeys(profile == "default" ? "" : profile);
  if (k.id.empty()) return c;   // a public bucket
  for (auto *s : {&k.id, &k.secret, &k.token})
    for (unsigned char x : *s)
      if (x <= 32 || x == 127 || (s == &k.id && x == ':')) throw Error("the AWS credentials for '" + u.base + "' have characters that none can have");
  c.args.insert(c.args.end(), {"--aws-sigv4", "aws:amz:" + region + ":s3"});
  c.config = curlLine("user", k.id + ":" + k.secret);
  if (!k.token.empty()) c.config += curlLine("header", "x-amz-security-token: " + k.token);
  return c;
}

Strs curlFor(const WebCache &c, const Strs &more) {
  Strs a{"curl", "--silent", "--show-error", "--connect-timeout", std::to_string(conf.connectTimeout), "--speed-limit", "1", "--speed-time", "120", "--user-agent", "nfcxx-nix",
         "--proto", "=https,http,file"};
  a.insert(a.end(), c.args.begin(), c.args.end());
  a.insert(a.end(), more.begin(), more.end());
  a.insert(a.end(), {"--config", "-"});
  return a;
}
// what a server said: S3 has a code in its answer, which can also have parts of the request that are not to be shown
Str said(const RunResult &r, const Str &body) {
  std::smatch m;
  static const std::regex re("<Code>([A-Za-z0-9]{1,60})</Code>");
  Str t = "HTTP status " + trim(r.out.substr(r.out.rfind('\n') + 1));
  if (std::regex_search(body, m, re)) t += " " + m[1].str();
  return t;
}
bool webCode(const RunResult &r, const char *code) { return endsWith(trim(r.out), code); }
}  // namespace

WebCache webCache(const Str &uri, StrMap *rest) {
  static std::mutex mu;
  static std::map<Str, std::pair<WebCache, StrMap>> known;   // a credential_process runs once
  std::lock_guard<std::mutex> g(mu);
  auto it = known.find(uri);
  if (it == known.end()) {
    UriParts u = parseStoreUri(uri);
    WebCache c;
    StrMap r;
    if (startsWith(uri, "s3://")) c = s3Cache(u, &r);
    else if (startsWith(uri, "http://") || startsWith(uri, "https://") || startsWith(uri, "file://")) {
      c.base = u.base, r = u.params;
      while (c.base.size() > 8 && c.base.back() == '/') c.base.pop_back();
      c.name = c.base;
      size_t s = c.name.find("://") + 3, at = c.name.substr(0, c.name.find('/', s)).rfind('@');
      if (at != Str::npos && at > s) c.name.erase(s, at + 1 - s);
      c.args = {"--location"};
      for (auto &x : curlLogin()) c.args.push_back(x);
    } else throw Error("the store '" + u.base + "' is not a binary cache");
    it = known.emplace(uri, std::make_pair(c, r)).first;
  }
  if (rest) *rest = it->second.second;
  else if (it->second.first.s3)
    for (auto &[k, v] : it->second.second)
      throw Error("parameter '" + k + "' of '" + it->second.first.name +
                  "' is not supported here (only region, profile, endpoint, scheme and addressing-style)");
  return it->second.first;
}

static Str curlSaid(const WebCache &c, const RunResult &r) {
  return trim(r.err) + (c.s3 && r.status == 47 ? ": it sends us to another place. Is 'region' right?" : "");
}
// S3 signs the encoded form of a name, whatever is sent
static Str urlOf(const WebCache &c, const Str &name) { return c.base + "/" + (c.s3 ? percentEncode(name, "/") : name); }
std::optional<Str> webGet(const WebCache &c, const Str &name) {
  if (startsWith(c.base, "file://")) {
    const Str f = percentDecode(c.base.substr(7)) + "/" + name;
    return exists(f) ? std::optional<Str>(readFile(f)) : std::nullopt;
  }
  TmpDir t;
  RunOpts o;
  o.input = c.config + curlLine("url", urlOf(c, name));
  auto r = hostTry(curlFor(c, {"--retry", std::to_string(conf.attempts - 1), "--output", hostPath(t.path + "/f"), "--max-filesize", "10485760", "--write-out", "%{http_code}"}), o);
  Str body = exists(t.path + "/f") ? readFile(t.path + "/f") : "";
  if (webCode(r, "404")) return {};
  if (r.status || !webCode(r, "200")) throw Error("cannot read '" + name + "' of '" + c.name + "': " + (r.status ? curlSaid(c, r) : said(r, body)));
  return body;
}
void s3Check(const WebCache &c) {
  static std::mutex mu;
  static StrSet good;
  std::lock_guard<std::mutex> g(mu);
  if (good.count(c.base)) return;
  auto t = webGet(c, "nix-cache-info");
  if (!t) throw Error("'" + c.name + "' is not a binary cache: it has no 'nix-cache-info'");
  for (auto &l : splitStr(*t, '\n'))
    if (startsWith(l, "StoreDir:") && trim(l.substr(9)) != storeDir) throw Error("the binary cache '" + c.name + "' is for the store directory '" +
        trim(l.substr(9)) + "'");
  good.insert(c.base);
}
StrSet webHas(const WebCache &c, const Strs &names) {
  StrSet have;
  if (names.empty()) return have;
  TmpDir t;
  RunOpts o;
  o.input = c.config;
  for (auto &n : names) o.input += curlLine("url", urlOf(c, n)) + curlLine("output", hostPath(t.path + "/f"));
  auto r = hostTry(curlFor(c, {"--head", "--parallel", "--parallel-max", "32", "--retry", std::to_string(conf.attempts - 1), "--write-out",
                               "%{http_code} %{exitcode} %{url}\\n"}), o);
  size_t answers = 0;
  for (auto &l : splitStr(r.out, '\n')) {
    auto w = words(l);
    if (w.size() != 3) continue;
    if (w[0] == "200") have.insert(w[2].substr(c.base.size() + 1));
    else if (w[0] != "404" && w[0] != "403")
      throw Error("cannot ask '" + c.name + "' what it has: " + (w[0] == "000" ? trim(r.err) : "HTTP status " + w[0]));
    answers++;
  }
  if (answers != names.size()) throw Error("cannot ask '" + c.name + "' what it has: " + trim(r.err));
  return have;
}
void webPut(const WebCache &c, const Str &name, const Str &file, const Str &type) {
  TmpDir t;
  RunOpts o;
  o.input = c.config + curlLine("url", urlOf(c, name)) + curlLine("upload-file", hostPath(file)) + curlLine("header", "Content-Type: " + type);
  if (c.s3) o.input += curlLine("header", "x-amz-content-sha256: " + hashFile("sha256", file).hex());   // the signature is for these contents
  auto r = hostTry(curlFor(c, {"--retry", std::to_string(conf.attempts - 1), "--output", hostPath(t.path + "/f"), "--write-out", "%{http_code}"}), o);
  Str body = exists(t.path + "/f") ? readFile(t.path + "/f") : "";
  if (r.status || !(r.out.size() == 3 && r.out[0] == '2'))
    throw Error("cannot write '" + name + "' to '" + c.name + "': " + (r.status ? curlSaid(c, r) : said(r, body)));
}
