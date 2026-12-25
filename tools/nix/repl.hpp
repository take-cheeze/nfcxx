// "nix repl" (docs/notes/nix.md, "repl")
#pragma once
#include "eval.hpp"

struct ReplHooks {                                  // of main.cpp
  std::function<Value *(const Str &)> installable;  // a flake's attribute; for "" what --file or --expr says
  std::function<void(Value &)> autoCall;            // calls a function that takes a set with the --arg values
  std::function<Value *(const Str &)> flake;        // all of a flake
  std::function<Str(Value &)> drvPath;
  std::function<void()> forget;                     // the flakes that were read
};
extern const ReplHooks *debugHooks;                 // for the debugger, which debugStop() of eval.hpp starts
int repl(const Strs &installables, bool fileOrExpr, const ReplHooks &h);

// one line from the terminal with editing, history and completion, or from another input as it is; nothing at the end
struct LineEditor {
  Strs history;
  Str historyFile;
  bool interrupted = false;                         // the last line was given up with Control-C
  std::function<Strs(const Str &word, bool first)> complete;   // what WORD, the end of the text before the cursor, can become
  explicit LineEditor(const Str &file);
  std::optional<Str> read(const Str &prompt);
  void add(const Str &line);

 private:
  Str in;
  size_t at = 0;
  int key();
  std::optional<Str> edit(const Str &prompt);
};
