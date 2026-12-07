// The PHP front end's lowering (docs/notes/php-pathb.md): PHP's syntax tree (php-ast's, read by php_tree.hpp) to a Path B
// IR module (the contract of docs/notes/pathb-stage2.md; this is a producer in the sense of its section 1, marked
// (producer "php")).
#ifndef NFCXX_PHP_LOWER_HPP
#define NFCXX_PHP_LOWER_HPP

#include <string>

#include "php_tree.hpp"

namespace php {

// The IR module of FILE (the tree of a PHP file, a STMT_LIST). SOURCE_NAME names the module. Throws Refused for a
// construct outside the subset.
// A call of a PHP library function the runtime does not have: refused (false), or a call by name that fails when it
// runs, as in a php without that extension (true: programs that check function_exists and bring polyfills).
extern bool defer_missing;
// Keep provably scalar local variables (null, bool, int, float) of functions in registers (--unbox).
extern bool unbox;
std::string lower_module(const Node &file, const std::string &source_name, const std::string &id = "0");

}  // namespace php

#endif  // NFCXX_PHP_LOWER_HPP
