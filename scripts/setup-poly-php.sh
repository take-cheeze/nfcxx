#!/usr/bin/env bash
# nfcpoly's "php" backend (lib/poly/nfcpoly_php.cpp, docs/notes/poly.md "PHP"): builds tools/phpfe's lowering
# (build/phpfe/php_lower) and runtime (build/phpfe/phprt.o) with scripts/php-build.sh. The same for both back ends: the
# runtime is C built by the host compiler, and the program links it with -rdynamic, since nfcast's IR interpreter finds
# its functions with dlsym. Exit 3 (a SKIP for tests/poly/run.sh) without the php CLI or its php-ast extension, which
# php_lower parses with at run time.
cd "$(dirname "$0")/.."
php=${PHP:-php}
if ! command -v "$php" > /dev/null 2>&1; then echo "setup-poly-php: no php CLI (apt-get install php-cli php-ast)"; exit 3; fi
if ! "$php" -r 'exit(extension_loaded("ast") ? 0 : 1);' 2> /dev/null; then
  echo "setup-poly-php: php has no php-ast extension (apt-get install php-ast)"; exit 3
fi
scripts/php-build.sh --emit-ir tests/phpfe/run/arith.php > /dev/null || { echo "setup-poly-php: scripts/php-build.sh failed"; exit 1; }
[ -x build/phpfe/php_lower ] && [ -f build/phpfe/phprt.o ] || { echo "setup-poly-php: build/phpfe is incomplete"; exit 1; }
echo "setup-poly-php: build/phpfe/php_lower and build/phpfe/phprt.o are ready"
