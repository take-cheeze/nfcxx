// Linux helper for a single edit session. The parent never parses user code.
// Children get private copies of the deserialized libraries via fork().
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <cerrno>
#include <sys/wait.h>
#include <unistd.h>
#include "ast/crate.hpp"
#include "hir/hir.hpp"
#include "hir/visitor.hpp"

using Libraries = std::map<std::string, HIR::CratePtr>;
static Libraries libraries;

// In the pinned compiler ConvertHIR_Bind walks every external crate twice.
// Skip only those walks over the exact core object bound before fork. All
// other visitors, including later passes over core, still run normally.
static const HIR::Crate* bound_core;
static bool binding;

extern void bind_crate(HIR::Crate&) asm("__real_" BIND_SYMBOL);
extern void session_bind(HIR::Crate&) asm("__wrap_" BIND_SYMBOL);
void session_bind(HIR::Crate& crate)
{
    binding = true;
    bind_crate(crate);
    binding = false;
}

extern void visit(HIR::Visitor*, HIR::Crate&) asm("__real_" VISIT_SYMBOL);
extern void session_visit(HIR::Visitor*, HIR::Crate&) asm("__wrap_" VISIT_SYMBOL);
void session_visit(HIR::Visitor* visitor, HIR::Crate& crate)
{
    if (!binding || &crate != bound_core)
        visit(visitor, crate);
}

// GNU ld redirects calls in mrustc's existing objects. The build
// script extracts the C++ symbol names from the pinned compiler.
extern HIR::CratePtr load(const std::string&) asm("__real_" HIR_SYMBOL);
extern HIR::CratePtr cached_load(const std::string&) asm("__wrap_" HIR_SYMBOL);
HIR::CratePtr cached_load(const std::string& path)
{
    auto it = libraries.find(path);
    if (it == libraries.end())
        return load(path);
    auto crate = std::move(it->second);
    libraries.erase(it);
    return crate;
}

extern AST::Crate parse(std::string, AST::Edition) asm("__real_" PARSE_SYMBOL);
extern AST::Crate session(std::string, AST::Edition) asm("__wrap_" PARSE_SYMBOL);
AST::Crate session(std::string file, AST::Edition edition)
{
    const auto* env = std::getenv("MRUSTC_STD");
    if (!env || !*env) {
        std::cerr << "Use scripts/mrustc-session.rb to start the compiler\n";
        _exit(1);
    }
    const std::string dir = env;
    for (const char* name : {"libcore.rlib", "liballoc.rlib", "libstd.rlib"}) {
        const auto path = dir + "/" + name;
        libraries.emplace(path, load(path));
    }
    auto& core = libraries.at(dir + "/libcore.rlib");
    // Bind core as an external dependency of an empty crate. A core with
    // dependencies needs the real crate graph, so leave it to the child.
    if (core->m_ext_crates.empty()) {
        static HIR::Crate root;
        root.m_lang_items = core->m_lang_items;
        auto& dep = root.m_ext_crates[core->m_crate_name];
        dep.m_data = std::move(core);
        bind_crate(root);
        core = std::move(dep.m_data);
        bound_core = &*core;
    }
    std::cout.flush();
    // The driver sends one byte per request. FD 3 carries only completion
    // status, independent of mrustc's diagnostic and timing output.
    char request;
    while (read(0, &request, 1) == 1) {
        pid_t child = fork();
        if (child == 0) {
            close(3);
            if (!std::freopen("/dev/null", "r", stdin))
                _exit(1);
            return parse(std::move(file), edition);
        }
        if (child < 0)
            _exit(1);
        int status;
        while (waitpid(child, &status, 0) < 0)
            if (errno != EINTR) _exit(1);
        if (write(3, WIFEXITED(status) && WEXITSTATUS(status) == 0 ? "0\n" : "1\n", 2) != 2)
            _exit(1);
    }
    _exit(0);
}
