// php_lower: prints the Path B IR module of a PHP source file on stdout (php_lower.hpp, docs/notes/php-pathb.md).
//
//   php_lower prog.php > prog.ir
//   php_lower --tree prog.tree prog.php > prog.ir
//
// The source is parsed by PHP itself: php_lower runs `$PHP php_ast_dump.php prog.php` (PHP: the php CLI, `php` by
// default, with the php-ast extension; php_ast_dump.php: $PHPFE_AST_DUMP, or the path built in) and reads the tree it
// prints. --tree reads a tree printed before instead.
//
// Exit status: 0 the module is printed; 3 refused (a construct outside the subset; nothing on stdout); 1 a syntax error,
// a file that cannot be read, or no PHP parser; 2 usage.
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <iterator>
#include <string>

#include "php_lower.hpp"

#ifndef PHPFE_AST_DUMP
#define PHPFE_AST_DUMP "php_ast_dump.php"
#endif

namespace {

// The stdout of `PHP DUMPER FILE`; its stderr passes through. Returns the exit status (-1: could not run).
int run_dumper(const char *file, std::string &out) {
  const char *php = std::getenv("PHP");
  if (!php || !*php) php = "php";
  const char *dumper = std::getenv("PHPFE_AST_DUMP");
  if (!dumper || !*dumper) dumper = PHPFE_AST_DUMP;
  int fds[2];
  if (pipe(fds) != 0) return -1;
  pid_t pid = fork();
  if (pid < 0) return -1;
  if (pid == 0) {
    dup2(fds[1], 1);
    close(fds[0]);
    close(fds[1]);
    execlp(php, php, "-d", "display_errors=stderr", dumper, file, static_cast<char *>(nullptr));
    std::fprintf(stderr, "php_lower: cannot run %s: %s\n", php, std::strerror(errno));
    _exit(127);
  }
  close(fds[1]);
  char buf[65536];
  ssize_t n;
  while ((n = read(fds[0], buf, sizeof buf)) > 0) out.append(buf, static_cast<std::size_t>(n));
  close(fds[0]);
  int st = 0;
  if (waitpid(pid, &st, 0) < 0) return -1;
  return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

}  // namespace

int main(int argc, char **argv) {
  const char *tree_file = nullptr;
  std::string id = "0";
  int i = 1;
  for (; i + 1 < argc; i += 2) {
    if (std::strcmp(argv[i], "--tree") == 0) tree_file = argv[i + 1];
    else if (std::strcmp(argv[i], "--id") == 0) id = argv[i + 1];
    else if (std::strcmp(argv[i], "--defer-missing") == 0) {
      php::defer_missing = true;
      --i;
    } else if (std::strcmp(argv[i], "--unbox") == 0) {
      php::unbox = true;
      --i;
    }
    else break;
  }
  if (argc != i + 1) {
    std::fprintf(stderr, "usage: %s [--tree prog.tree] [--id ID] [--defer-missing] [--unbox] prog.php\n", argv[0]);
    return 2;
  }
  const char *file = argv[i];
  std::string text;
  if (tree_file) {
    std::ifstream in(tree_file, std::ios::binary);
    if (!in) {
      std::fprintf(stderr, "%s: cannot open\n", tree_file);
      return 1;
    }
    text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  } else {
    int st = run_dumper(file, text);
    if (st != 0) {
      if (st != 1) std::fprintf(stderr, "php_lower: no PHP parser (php with the php-ast extension, see php_ast_dump.php)\n");
      return 1;
    }
  }
  try {
    std::shared_ptr<php::Node> tree = php::read_tree(text);
    std::string ir = php::lower_module(*tree, file, id);
    std::fwrite(ir.data(), 1, ir.size(), stdout);
  } catch (const php::Refused &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 3;
  } catch (const std::exception &e) {
    std::fprintf(stderr, "%s: %s\n", file, e.what());
    return 1;
  }
  return 0;
}
