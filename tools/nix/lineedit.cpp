// The line editor of "nix repl": Emacs keys, history in a file, completion, on one row that scrolls.
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <wchar.h>

#include <algorithm>
#include <cerrno>
#include <clocale>
#include <utility>

#include "repl.hpp"

namespace {
bool cont(char c) { return ((unsigned char)c & 0xc0) == 0x80; }   // in a UTF-8 character
size_t back(const Str &s, size_t p) {
  if (p) p--;
  while (p && cont(s[p])) p--;
  return p;
}
size_t ahead(const Str &s, size_t p) {
  if (p < s.size()) p++;
  while (p < s.size() && cont(s[p])) p++;
  return p;
}
bool wordChar(char c) { return isalnum((unsigned char)c) || (unsigned char)c >= 128; }
size_t wordBack(const Str &s, size_t p) {
  while (p && !wordChar(s[p - 1])) p--;
  while (p && wordChar(s[p - 1])) p--;
  return p;
}
size_t wordAhead(const Str &s, size_t p) {
  while (p < s.size() && !wordChar(s[p])) p++;
  while (p < s.size() && wordChar(s[p])) p++;
  return p;
}
// the columns of S[B, E), without a terminal's colour sequences
int columns(const Str &s, size_t b, size_t e) {
  int n = 0;
  mbstate_t st{};
  while (b < e) {
    if (s[b] == '\x1b') {
      while (b < e && s[b] != 'm') b++;
      b++;
      continue;
    }
    wchar_t w;
    size_t k = mbrtowc(&w, s.data() + b, e - b, &st);
    if (k == 0 || k > 4) k = 1, w = L'?', st = {};
    n += std::max(0, wcwidth(w)), b += k;
  }
  return n;
}
void out(const Str &s) {
  for (size_t o = 0; o < s.size();) {
    ssize_t n = write(1, s.data() + o, s.size() - o);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return;
    o += (size_t)n;
  }
}
struct Raw {
  termios was{};
  Raw() {
    tcgetattr(0, &was);
    termios t = was;
    t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN), t.c_iflag &= ~(tcflag_t)(ICRNL | IXON);
    t.c_cc[VMIN] = 1, t.c_cc[VTIME] = 0;
    tcsetattr(0, TCSADRAIN, &t);
  }
  ~Raw() { end(); }
  void end() { tcsetattr(0, TCSADRAIN, &was); }
};
int width() {
  winsize w{};
  return ioctl(1, TIOCGWINSZ, &w) == 0 && w.ws_col > 20 ? w.ws_col : 80;
}
enum { kUp = 1000, kDown, kLeft, kRight, kHome, kEnd, kDelete, kWordLeft, kWordRight, kWordDelete, kWordRub, kNone };
constexpr int ctrl(char c) { return c & 31; }
constexpr size_t kept = 5000;
}  // namespace

LineEditor::LineEditor(const Str &file) : historyFile(file) {
  if (!isatty(0)) return;
  setlocale(LC_CTYPE, "");
  if (mbtowc(nullptr, nullptr, 0), MB_CUR_MAX == 1) setlocale(LC_CTYPE, "C.UTF-8");
  if (historyFile.empty() || !exists(historyFile)) return;
  for (auto &l : splitStr(readFile(historyFile), '\n'))
    if (!l.empty()) history.push_back(l);
  if (history.size() <= kept) return;
  history.erase(history.begin(), history.end() - (long)kept);
  Str t = historyFile + "." + std::to_string(getpid());
  writeFile(t, joinStr("\n", history) + "\n");
  rename(t.c_str(), historyFile.c_str());
}
void LineEditor::add(const Str &line) {
  if (!isatty(0) || line.empty() || (!history.empty() && history.back() == line)) return;
  history.push_back(line);
  if (historyFile.empty()) return;
  try {
    mkdirs(dirName(historyFile));
    if (FILE *f = fopen(historyFile.c_str(), "ae")) fputs((line + "\n").c_str(), f), fclose(f);
  } catch (Error &) {   // no history then
    historyFile.clear();
  }
}
std::optional<Str> LineEditor::read(const Str &prompt) {
  interrupted = false;
  if (isatty(0) && isatty(1)) return edit(prompt);
  for (;;) {
    if (size_t e = in.find('\n', at); e != Str::npos) {
      Str r = in.substr(at, e - at);
      at = e + 1;
      return r;
    }
    in.erase(0, at), at = 0;
    char b[65536];
    ssize_t n = ::read(0, b, sizeof b);
    if (n < 0 && errno == EINTR) continue;
    if (n > 0) in.append(b, (size_t)n);
    else {
      if (in.empty()) return {};
      return std::exchange(in, "");
    }
  }
}
int LineEditor::key() {
  auto byte = [&]() -> int {
    if (at < in.size()) return (unsigned char)in[at++];
    in.resize(256), at = 0;
    ssize_t n;
    while ((n = ::read(0, in.data(), in.size())) < 0 && errno == EINTR) {}
    in.resize(n > 0 ? (size_t)n : 0);
    return in.empty() ? -1 : (unsigned char)in[at++];
  };
  int c = byte();
  if (c != 27) return c;
  c = byte();
  if (c == 'b') return kWordLeft;
  if (c == 'f') return kWordRight;
  if (c == 'd') return kWordDelete;
  if (c == 127 || c == 8) return kWordRub;
  if (c != '[' && c != 'O') return kNone;
  Str num;
  while ((c = byte()) >= 0 && (isdigit(c) || c == ';')) num += (char)c;
  bool word = num.size() > 1 && (num.back() == '5' || num.back() == '3') && num.find(';') != Str::npos;
  switch (c) {
    case 'A': return kUp;
    case 'B': return kDown;
    case 'C': return word ? kWordRight : kRight;
    case 'D': return word ? kWordLeft : kLeft;
    case 'H': return kHome;
    case 'F': return kEnd;
    case '~': return num == "1" || num == "7" ? kHome : num == "4" || num == "8" ? kEnd : num == "3" ? kDelete : kNone;
    default: return kNone;
  }
}
std::optional<Str> LineEditor::edit(const Str &prompt) {
  static Str killed;
  Raw raw;
  Str s, mine, search;   // the text; what was typed before going through the history; what Control-R looks for
  size_t p = 0, from = 0, hist = history.size();
  bool searching = false;
  auto show = [&] {
    Str head = searching ? "(search '" + search + "') " : prompt;
    int room = std::max(10, width() - columns(head, 0, head.size()) - 1);
    from = std::min(from, p);
    while (columns(s, from, p) >= room) from = ahead(s, from);
    size_t to = from;
    for (int n = 0; to < s.size(); to = ahead(s, to))
      if ((n += columns(s, to, ahead(s, to))) >= room) break;
    out("\r" + head + s.substr(from, to - from) + "\x1b[K\r\x1b[" + std::to_string(columns(head, 0, head.size()) + columns(s, from, p)) + "C");
  };
  auto pick = [&](size_t i) {
    if (i > history.size()) return;
    if (hist == history.size()) mine = s;
    hist = i, s = i == history.size() ? mine : history[i], p = s.size();
  };
  auto find = [&](size_t before) {
    for (size_t i = std::min(before, history.size()); i-- > 0;)
      if (history[i].find(search) != Str::npos) return pick(i);
    out("\a");
  };
  auto cut = [&](size_t b, size_t e) { killed = s.substr(b, e - b), s.erase(b, e - b), p = b; };
  for (;;) {
    show();
    int c = key();
    if (searching) {
      if (c == ctrl('r')) {
        find(hist);
        continue;
      }
      if (c >= 32 && c < 1000 && c != 127) {
        search += (char)c, find(hist == history.size() ? hist : hist + 1);
        continue;
      }
      if (c == 127 || c == 8) {
        if (!search.empty()) search.resize(back(search, search.size()));
        continue;
      }
      searching = false;
      if (c == ctrl('g')) {
        pick(history.size());
        continue;
      }
    }
    switch (c) {
      case -1: return out("\n"), std::nullopt;
      case '\r': case '\n':
        p = s.size(), show();
        raw.end(), out("\n");   // in this order: from the new line on Control-C is a signal
        return s;
      case ctrl('c'):
        out("^C\n"), interrupted = true;
        return "";
      case ctrl('d'):
        if (s.empty()) return out("\n"), std::nullopt;
        [[fallthrough]];
      case kDelete: s.erase(p, ahead(s, p) - p); break;
      case 127: case 8: {
        size_t b = back(s, p);
        s.erase(b, p - b), p = b;
        break;
      }
      case ctrl('a'): case kHome: p = 0; break;
      case ctrl('e'): case kEnd: p = s.size(); break;
      case ctrl('b'): case kLeft: p = back(s, p); break;
      case ctrl('f'): case kRight: p = ahead(s, p); break;
      case kWordLeft: p = wordBack(s, p); break;
      case kWordRight: p = wordAhead(s, p); break;
      case ctrl('k'): cut(p, s.size()); break;
      case ctrl('u'): cut(0, p); break;
      case ctrl('w'): {
        size_t b = p;
        while (b && s[b - 1] == ' ') b--;
        while (b && s[b - 1] != ' ') b--;
        cut(b, p);
        break;
      }
      case kWordRub: cut(wordBack(s, p), p); break;
      case kWordDelete: cut(p, wordAhead(s, p)); break;
      case ctrl('y'): s.insert(p, killed), p += killed.size(); break;
      case ctrl('l'): out("\x1b[H\x1b[2J"); break;
      case ctrl('p'): case kUp:
        if (hist) pick(hist - 1);
        break;
      case ctrl('n'): case kDown: pick(hist + 1); break;
      case ctrl('r'): searching = true, search.clear(); break;
      case '\t': {
        size_t b = p;
        while (b && !strchr(" \t()[]{};,=+*!<>\"'$&|?", s[b - 1])) b--;
        Str word = s.substr(b, p - b);
        Strs all = complete ? complete(word, trim(s.substr(0, b)).empty()) : Strs();
        if (all.empty()) {
          out("\a");
          break;
        }
        Str common = all[0];
        for (auto &x : all) common.resize((size_t)(std::mismatch(common.begin(), common.end(), x.begin(), x.end()).first - common.begin()));
        while (!common.empty() && common.size() < all[0].size() && cont(all[0][common.size()])) common.pop_back();
        if (common.size() > word.size()) s.replace(b, p - b, common), p = b + common.size();
        else if (all.size() > 1) {
          size_t w = 0, shown = std::min<size_t>(all.size(), 200);
          size_t dot = word.rfind(word.find('/') == Str::npos ? '.' : '/');   // of a.b.c or a/b/c only the last part
          for (auto &x : all) w = std::max(w, x.size() - (dot == Str::npos ? 0 : dot + 1) + 2);
          size_t per = std::max<size_t>(1, (size_t)width() / w);
          Str t = "\n";
          for (size_t i = 0; i < shown; i++) {
            Str x = all[i].substr(dot == Str::npos ? 0 : dot + 1);
            t += x + ((i + 1) % per && i + 1 < shown ? Str(w - x.size(), ' ') : "\n");
          }
          if (shown < all.size()) t += "... and " + std::to_string(all.size() - shown) + " more\n";
          out(t);
        }
        break;
      }
      default:
        if (c < 32 || c >= 1000) break;
        s.insert(p++, 1, (char)c);
        while (at < in.size() && cont(in[at])) s.insert(p++, 1, in[at++]);   // the rest of the character
    }
  }
}
