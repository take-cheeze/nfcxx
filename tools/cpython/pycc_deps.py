"""The Python modules a program imports, for pycc to compile (docs/notes/cpython-pathb.md).

    python3 -I -S pycc_deps.py [--reach] MAIN.py

Prints NAME=FILE for each Python source module that the program's imports load, in the order they were loaded. The
program's own code is not run: its import statements (wherever they are) are executed, and so are the attribute
lookups the program writes on an imported module (np.random, np.linalg.norm), which load a package's lazy submodules.
Every Python module this process has loaded is listed: the interpreter's start-up modules (codecs, io, abc, ...) and
this script's own imports too. One that the compiled program's interpreter has loaded already when it starts is never
imported again, so compiling it costs some build time and nothing else. The modules that print an uncaught exception
(traceback) are always listed.

With --reach, the standard-library modules that the listed modules can import as they run are listed too: each one that
an import statement of a listed module names (in a function too), and so on, found from the source alone (they are not
imported here). The ones for other systems come too (asyncio.windows_events), as the source does not say which runs.
"""

import ast
import importlib
import os
import pkgutil
import sys
import sysconfig

# imported by the runtime itself: CPython prints an uncaught exception with the traceback module
ALWAYS = ["traceback"]
# the subpackages of an installed package that are its tests or developer tools
SKIP = {"tests", "test", "testing", "conftest", "__main__", "_pyinstaller", "f2py"}
# the standard library that --reach leaves out: tests, GUIs, tools of the Python distribution, and the modules that act
# when imported (this prints, antigravity opens a browser)
REACH_SKIP = {"test", "idlelib", "tkinter", "turtle", "turtledemo", "lib2to3", "ensurepip", "venv", "pydoc_data", "this",
              "antigravity", "__phello__", "__hello__", "_pyrepl"}


def import_statements(tree):
    """The import statements of the program, at any depth (in functions and classes too)."""
    for node in ast.walk(tree):
        if isinstance(node, (ast.Import, ast.ImportFrom)):
            yield node


def attribute_chains(tree):
    """Each NAME.a.b... the program writes, as (NAME, [a, b, ...])."""
    for node in ast.walk(tree):
        if isinstance(node, ast.Attribute):
            names = []
            cur = node
            while isinstance(cur, ast.Attribute):
                names.append(cur.attr)
                cur = cur.value
            if isinstance(cur, ast.Name):
                yield cur.id, list(reversed(names))


def named_modules(name, file):
    """The modules the import statements of module NAME (source FILE) name: X of `import X`, and X and X.Y of
    `from X import Y` (Y may be a submodule), relative ones made absolute."""
    try:
        with open(file, "rb") as f:
            tree = ast.parse(f.read(), file)
    except (OSError, SyntaxError, ValueError):
        return
    pkg = name if os.path.basename(file) == "__init__.py" else name.rpartition(".")[0]
    for node in import_statements(tree):
        if isinstance(node, ast.Import):
            for a in node.names:
                yield a.name
            continue
        if node.level:
            parts = pkg.split(".") if pkg else []
            if node.level - 1 > len(parts):
                continue
            parts = parts[:len(parts) - (node.level - 1)]
            mod = ".".join(parts + ([node.module] if node.module else []))
        else:
            mod = node.module
        if not mod:
            continue
        yield mod
        for a in node.names:
            yield mod + "." + a.name


def reach(listed, stdlib, installed):
    """The standard-library modules that LISTED ((name, file) pairs) name, and so on, as (name, file) pairs."""

    def source(name):
        parts = name.split(".")
        if parts[0] in REACH_SKIP or not all(p.isidentifier() for p in parts):
            return None
        base = os.path.join(stdlib, *parts)
        for f in (base + ".py", os.path.join(base, "__init__.py")):
            if os.path.isfile(f) and not os.path.realpath(f).startswith(installed):
                return f
        return None

    have = {name for name, _ in listed}
    todo = list(listed)
    found = []
    while todo:
        name, file = todo.pop()
        for mod in named_modules(name, file):
            parts = mod.split(".")
            for i in range(1, len(parts) + 1):
                sub = ".".join(parts[:i])
                if sub in have:
                    continue
                f = source(sub)
                if f is None:
                    break
                have.add(sub)
                found.append((sub, f))
                todo.append((sub, f))
    return found


def main():
    args = sys.argv[1:]
    want_reach = "--reach" in args
    path = [a for a in args if a != "--reach"][0]
    with open(path, "rb") as f:
        tree = ast.parse(f.read(), path)
    # site's directories are where installed packages are (this process runs with -S, as the compiled program does not
    # run site either)
    import site
    sys.path.extend(p for p in site.getsitepackages() if p not in sys.path)
    before = set()
    order = []

    def note():
        for name in list(sys.modules):
            if name not in before and name not in seen:
                seen.add(name)
                order.append(name)

    seen = set()
    sys.path.insert(0, os.path.dirname(os.path.abspath(path)))
    namespace = {}
    for mod in ALWAYS:
        importlib.import_module(mod)
    for node in import_statements(tree):
        # relative imports have no package here (the program is __main__)
        if isinstance(node, ast.ImportFrom) and node.level:
            continue
        try:
            exec(compile(ast.Module([node], []), path, "exec"), namespace)
        except Exception:
            pass   # an optional import (inside try/except ImportError, say) that this Python does not have
    note()
    for base, attrs in attribute_chains(tree):
        obj = namespace.get(base)
        for a in attrs:
            if not isinstance(obj, type(sys)):
                break
            try:
                obj = getattr(obj, a)
            except Exception:
                break
    note()
    # A package installed beside the standard library (numpy, say) imports parts of itself lazily, inside its functions
    # (numpy's unique() imports numpy.ma): every submodule of such a package that the program imports is loaded too, but
    # for the ones that are its own tests or tools (SKIP), which the program gets only by naming them.
    stdlib = os.path.realpath(sysconfig.get_paths()["stdlib"]) + os.sep
    installed = tuple(os.path.realpath(p) + os.sep for p in site.getsitepackages())   # (site-packages is under stdlib)
    tops = set()
    for top in sorted({n.split(".")[0] for n in order}):
        pkg = sys.modules.get(top)
        paths = getattr(pkg, "__path__", None)
        origin = getattr(getattr(pkg, "__spec__", None), "origin", None)
        if not paths or not isinstance(origin, str):
            continue
        where = os.path.realpath(origin)
        if where.startswith(stdlib) and not where.startswith(installed):
            continue
        tops.add(top)
        for info in pkgutil.walk_packages(paths, top + ".", onerror=lambda name: None):
            if SKIP & set(info.name.split(".")[1:]):
                continue
            try:
                importlib.import_module(info.name)
            except BaseException:
                pass
    # What the walk loaded beyond the package itself and the standard library is some tool's (a numpy submodule that
    # imports pytest or mypy for its developers): left out, as the program does not import it.
    walked = set(sys.modules) - seen - before

    def keep(name):
        if name.split(".")[0] in tops:
            return True
        origin = getattr(getattr(sys.modules.get(name), "__spec__", None), "origin", None)
        if not isinstance(origin, str) or not os.path.isabs(origin):
            return True
        where = os.path.realpath(origin)
        return where.startswith(stdlib) and not where.startswith(installed)

    for name in list(walked):
        if not keep(name):
            seen.add(name)   # (not listed)
    note()
    listed = []
    for name in order:
        if name == "__main__":   # this script (the program is the compiled program's __main__)
            continue
        mod = sys.modules.get(name)
        spec = getattr(mod, "__spec__", None)
        origin = getattr(spec, "origin", None)
        if not (isinstance(origin, str) and origin.endswith(".py")):
            origin = getattr(mod, "__file__", None)   # a frozen module (os, stat, ...) has its source file here
        if isinstance(origin, str) and origin.endswith(".py"):
            listed.append((name, origin))
    # (the program's own imports are among those its modules name)
    if want_reach:
        listed += reach(listed + [("__main__", path)], stdlib, installed)
    for name, origin in listed:
        print(f"{name}={origin}")


if __name__ == "__main__":
    main()
