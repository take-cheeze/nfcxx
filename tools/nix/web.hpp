// Transfers over HTTP(S), FTP and file:// by the bundled libcurl (docs/notes/nix.md, "Downloads"). One process does them for the whole
// command, outside of the namespace: it keeps the connections, and a secret is only in its memory and in ours.
#pragma once
#include "util.hpp"

struct WebReq {
  Str url;
  Str output;               // where to write the body; it is /dev/null's without one
  Str upload;               // PUT this file
  std::optional<Str> post;
  Strs headers;             // "Name: value"
  Str user, sigv4;          // "ID:SECRET", and the scope of an AWS signature by them
  bool head = false;
  bool fail = true;         // an HTTP status of 400 and more is an error, without a body
  bool wantHeaders = false;
  bool refused = false;     // a refused connection is tried again too
  int redirects = 50;       // how many are followed
  bool atRedirects = false; // more of them are an error; without it and with redirects = 0, one is an answer like any other
  uint64_t maxSize = 0;
  int stall = 0;            // seconds without a byte that are too many; 0: the setting stalled-download-timeout
  bool netrc = true;        // the setting netrc-file counts
};
struct WebAnswer {
  int code = 0;             // libcurl's: 0 is good
  long status = 0;          // HTTP's
  Str url, redirect;        // where it came from in the end; where it sends us to
  Str headers, error;       // of every answer on the way; what went wrong, in words
};
// all of them at the same time, or as many as is good for the server; the answers are in the order of the requests
std::vector<WebAnswer> webRun(const std::vector<WebReq> &reqs);
WebAnswer webRun(const WebReq &r);
// the body on a pipe: it is asked for as fast as it is read
struct WebPipe {
  int fd = -1;
  explicit WebPipe(const WebReq &r);
  WebAnswer wait();         // the transfer ends when FD is not read to its end
  ~WebPipe();
  WebPipe(const WebPipe &) = delete;
private:
  int answers = -1;
};

void webStart(int request, int body, int answers);   // host.cpp: hands them to the process
extern const char *const webProgram;        // the host agent's name for this
[[noreturn]] void webServe(int sock);       // the process: requests come from the agent as {file, body, answers} until it ends
