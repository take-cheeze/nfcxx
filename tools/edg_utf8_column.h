/* EDG reports source columns in characters (one per UTF-8 sequence); edg-tidy
   and edg-format index the file by byte. This converts between the two. */
#ifndef NFCXX_EDG_UTF8_COLUMN_H
#define NFCXX_EDG_UTF8_COLUMN_H

#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>

class EdgByteColumns {
 public:
  void load(const char *path) {
    text_.clear();
    lines_.assign(1, 0);
    FILE *f = fopen(path, "rb");
    if (f == NULL) return;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) text_.append(buf, n);
    fclose(f);
    for (size_t i = 0; i < text_.size(); ++i) {
      if (text_[i] == '\n') lines_.push_back(i + 1);
    }
  }

  /* 1-based character column on 1-based `line` -> 1-based byte column. */
  uint32_t byte_col(uint32_t line, uint32_t col) const {
    if (line == 0 || line > lines_.size() || col == 0) return col;
    const size_t start = lines_[line - 1];
    size_t pos = start;
    /* EDG skips a byte order mark without counting it. */
    if (line == 1 && text_.compare(0, 3, "\xef\xbb\xbf") == 0) pos = 3;
    for (uint32_t c = 1; c < col && pos < text_.size(); ++c) pos += sequence_length(pos);
    return (uint32_t)(pos - start + 1);
  }

 private:
  /* Bytes EDG counts as one character at `pos` (f_mbc_length in host_envir.c):
     a whole UTF-8 sequence, or a malformed byte with any continuation bytes
     that follow it. */
  size_t sequence_length(size_t pos) const {
    const unsigned char lead = (unsigned char)text_[pos];
    if (lead < 0x80) return 1;
    const size_t len = (lead & 0xE0) == 0xC0 ? 2
                     : (lead & 0xF0) == 0xE0 ? 3
                     : (lead & 0xF8) == 0xF0 ? 4 : 0;
    size_t n = 1;
    while (n < len && is_continuation(pos + n)) ++n;
    if (n == len) return len;
    for (n = 1; is_continuation(pos + n); ++n) {}
    return n;
  }

  bool is_continuation(size_t pos) const {
    return pos < text_.size() && ((unsigned char)text_[pos] & 0xC0) == 0x80;
  }

  std::string text_;
  std::vector<size_t> lines_;
};

#endif
