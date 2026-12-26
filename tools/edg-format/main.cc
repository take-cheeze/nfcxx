/*
edg-format -- a clang-format-like C/C++/C++26/CUDA source formatter backed by
the EDG front-end lexer (3rd/edg).
*/

#include "edg_lex_bridge.h"
#include "formatter.h"
#include "style.h"
#include "token.h"
#include "unwrapped_line.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

using namespace edgfmt;

namespace {

void print_usage(const char *prog) {
  std::cerr
      << "Usage: " << prog << " [options] [file ...]\n"
      << "Options:\n"
      << "  -i                        In-place edit <file>s\n"
      << "  --style=<string>          Style preset (LLVM, Google, Chromium, Mozilla, WebKit,\n"
      << "                            Microsoft, GNU, nfcxx, rmc), 'file', 'file:<path>',\n"
      << "                            or inline '{Key: Value, ...}'\n"
      << "  --fallback-style=<name>   Fallback style when --style=file finds no config (default: LLVM)\n"
      << "  --assume-filename=<path>  Filename for stdin style discovery and language detection\n"
      << "  --lines=<start>:<end>     Format only 1-based line range [start, end] (repeatable)\n"
      << "  -n, --dry-run             Do not make changes; check if formatting is needed\n"
      << "  --Werror                  Exit non-zero if formatting changes are needed (with --dry-run)\n"
      << "  --dump-config             Dump effective .clang-format YAML and exit\n"
      << "  --dump-tokens             Dump reconstructed EDG token stream (debug)\n"
      << "  -x <lang>                 Force language: c, c++, cuda\n"
      << "  -h, --help                Show this help\n";
}

bool ends_with(const std::string &s, const char *suf) {
  size_t sl = std::strlen(suf);
  return s.size() >= sl && s.compare(s.size() - sl, sl, suf) == 0;
}

void detect_language(const std::string &filename, const std::string &force_lang,
                     int &is_cpp, int &is_cuda) {
  if (force_lang == "c") {
    is_cpp = 0;
    is_cuda = 0;
    return;
  }
  if (force_lang == "cuda" || force_lang == "cu") {
    is_cpp = 1;
    is_cuda = 1;
    return;
  }
  if (force_lang == "c++" || force_lang == "cpp") {
    is_cpp = 1;
    is_cuda = 0;
    return;
  }
  if (ends_with(filename, ".cu") || ends_with(filename, ".cuh")) {
    is_cpp = 1;
    is_cuda = 1;
  } else if (ends_with(filename, ".c")) {
    is_cpp = 0;
    is_cuda = 0;
  } else {
    is_cpp = 1;
    is_cuda = 0;
  }
}

bool read_all_file(const std::string &path, std::string &out) {
  std::ifstream ifs(path, std::ios::binary);
  if (!ifs) return false;
  std::ostringstream ss;
  ss << ifs.rdbuf();
  out = ss.str();
  return true;
}

bool write_temp_file(const std::string &content, std::string &out_path) {
  char tmpl[] = "/tmp/edg-format-XXXXXX.cpp";
  int fd = mkstemps(tmpl, 4);
  if (fd < 0) return false;
  size_t written = 0;
  while (written < content.size()) {
    ssize_t n = write(fd, content.data() + written, content.size() - written);
    if (n <= 0) {
      close(fd);
      unlink(tmpl);
      return false;
    }
    written += (size_t)n;
  }
  close(fd);
  out_path = tmpl;
  return true;
}

bool parse_line_range(const std::string &spec, LineRange &out) {
  size_t colon = spec.find(':');
  if (colon == std::string::npos) return false;
  try {
    long s = std::stol(spec.substr(0, colon));
    long e = std::stol(spec.substr(colon + 1));
    if (s < 1 || e < s) return false;
    out.start = (uint32_t)s;
    out.end = (uint32_t)e;
    return true;
  } catch (...) {
    return false;
  }
}

int format_one(const std::string &src, const std::string &lex_path,
               const std::string &display_name, int is_cpp, int is_cuda,
               const FormatStyle &style, const std::vector<LineRange> &ranges,
               bool dump_tokens, std::string &formatted) {
  EdgRawToken *raw = nullptr;
  size_t raw_count = 0;
  int st = edg_format_lex_file(lex_path.c_str(), is_cpp, is_cuda, &raw, &raw_count);
  if (st > 2 && raw_count == 0) {
    std::cerr << "edg-format: EDG lexer failed on " << display_name << " (status " << st << ")\n";
    edg_format_free_tokens(raw, raw_count);
    return 1;
  }

  std::vector<FormatToken> tokens = reconstruct_tokens(src, raw, raw_count);
  edg_format_free_tokens(raw, raw_count);

  if (dump_tokens) {
    for (size_t i = 0; i < tokens.size(); i++) {
      const auto &t = tokens[i];
      std::cout << i << ": kind=" << t.kind << " line=" << t.line << ":" << t.col
                << " nl=" << t.newlines_before << " comment=" << t.is_comment
                << " text=[" << t.text << "]\n";
    }
    return 0;
  }

  std::vector<UnwrappedLine> lines = build_unwrapped_lines(src, tokens, style);
  formatted = format_lines(lines, style, src, ranges);
  return 0;
}

} // namespace

int main(int argc, char **argv) {
  bool in_place = false;
  bool dry_run = false;
  bool werror = false;
  bool dump_config = false;
  bool dump_tokens = false;
  std::string style_arg = "file";
  std::string fallback_style = "LLVM";
  std::string assume_filename;
  std::string force_lang;
  std::vector<LineRange> line_ranges;
  std::vector<std::string> files;

  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    if (a == "-h" || a == "--help") {
      print_usage(argv[0]);
      return 0;
    } else if (a == "-i") {
      in_place = true;
    } else if (a == "-n" || a == "--dry-run") {
      dry_run = true;
    } else if (a == "--Werror") {
      werror = true;
    } else if (a == "--dump-config") {
      dump_config = true;
    } else if (a == "--dump-tokens") {
      dump_tokens = true;
    } else if (a.rfind("--style=", 0) == 0) {
      style_arg = a.substr(8);
    } else if (a == "--style" && i + 1 < argc) {
      style_arg = argv[++i];
    } else if (a.rfind("--fallback-style=", 0) == 0) {
      fallback_style = a.substr(17);
    } else if (a.rfind("--assume-filename=", 0) == 0) {
      assume_filename = a.substr(18);
    } else if (a.rfind("--lines=", 0) == 0) {
      LineRange lr;
      if (!parse_line_range(a.substr(8), lr)) {
        std::cerr << "edg-format: invalid --lines range: " << a << "\n";
        return 2;
      }
      line_ranges.push_back(lr);
    } else if (a == "-x" && i + 1 < argc) {
      force_lang = argv[++i];
    } else if (!a.empty() && a[0] == '-' && a != "-") {
      std::cerr << "edg-format: unknown option: " << a << "\n";
      return 2;
    } else {
      files.push_back(a);
    }
  }

  if (dump_config) {
    FormatStyle style;
    std::string err;
    if (!resolve_style(style_arg, fallback_style, assume_filename, style, err)) {
      std::cerr << "edg-format: " << err << "\n";
      return 1;
    }
    std::cout << dump_style_yaml(style);
    return 0;
  }

  /* Stdin mode */
  if (files.empty() || (files.size() == 1 && files[0] == "-")) {
    std::ostringstream ss;
    ss << std::cin.rdbuf();
    std::string src = ss.str();

    std::string tmp_path;
    if (!write_temp_file(src, tmp_path)) {
      std::cerr << "edg-format: failed to create temp file\n";
      return 1;
    }

    FormatStyle style;
    std::string err;
    std::string name = assume_filename.empty() ? "stdin.cpp" : assume_filename;
    if (!resolve_style(style_arg, fallback_style, name, style, err)) {
      unlink(tmp_path.c_str());
      std::cerr << "edg-format: " << err << "\n";
      return 1;
    }

    int is_cpp = 1, is_cuda = 0;
    detect_language(name, force_lang, is_cpp, is_cuda);

    std::string formatted;
    int rc = format_one(src, tmp_path, name, is_cpp, is_cuda, style, line_ranges,
                        dump_tokens, formatted);
    unlink(tmp_path.c_str());
    if (rc != 0 || dump_tokens) return rc;

    if (dry_run) {
      if (formatted != src) {
        std::cerr << name << ": warning: code should be edg-formatted\n";
        return werror ? 1 : 0;
      }
      return 0;
    }
    std::cout << formatted;
    return 0;
  }

  int exit_code = 0;
  for (const auto &path : files) {
    std::string src;
    if (!read_all_file(path, src)) {
      std::cerr << "edg-format: cannot read file: " << path << "\n";
      exit_code = 1;
      continue;
    }

    FormatStyle style;
    std::string err;
    if (!resolve_style(style_arg, fallback_style, path, style, err)) {
      std::cerr << "edg-format: " << err << "\n";
      return 1;
    }

    int is_cpp = 1, is_cuda = 0;
    detect_language(path, force_lang, is_cpp, is_cuda);

    std::string formatted;
    int rc = format_one(src, path, path, is_cpp, is_cuda, style, line_ranges,
                        dump_tokens, formatted);
    if (rc != 0) {
      exit_code = 1;
      continue;
    }
    if (dump_tokens) continue;

    if (dry_run) {
      if (formatted != src) {
        std::cerr << path << ": warning: code should be edg-formatted\n";
        if (werror) exit_code = 1;
      }
      continue;
    }

    if (in_place) {
      if (formatted != src) {
        std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
        if (!ofs) {
          std::cerr << "edg-format: cannot write file: " << path << "\n";
          exit_code = 1;
          continue;
        }
        ofs << formatted;
      }
    } else {
      std::cout << formatted;
    }
  }

  return exit_code;
}
