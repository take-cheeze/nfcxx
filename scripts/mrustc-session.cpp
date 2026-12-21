// Linux helper for a single edit session. The parent never parses user code.
// Children get private copies of the deserialized libraries via fork().
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <set>
#include <cerrno>
#include <sys/wait.h>
#include <unistd.h>
#include "ast/crate.hpp"
#include "hir/hir.hpp"
#include "hir/visitor.hpp"

using Libraries = std::map<std::string, HIR::CratePtr>;
static Libraries libraries;

// In the pinned compiler ConvertHIR_Bind walks every external crate twice.
// Skip only those walks over the exact objects bound before fork.
// Later visitors and crates loaded by the child still run normally.
static std::set<const HIR::Crate*> bound;
static bool binding;
static const HIR::Crate* child_root;
static HIR::Crate prebound_root;
static bool prebound_sorted;

// A child compiles exactly one binary. Walking the bound HIR to free its
// heap just before exit dirties the parent's shared pages. Leave this one
// graph to the kernel, while still closing outputs and running normal cleanup.
extern void drop_crate(HIR::CratePtr*) asm("__real_" DROP_SYMBOL);
extern void session_drop(HIR::CratePtr*) asm("__wrap_" DROP_SYMBOL);
void session_drop(HIR::CratePtr* ptr)
{
    if (child_root && ptr->operator->() == child_root) {
        child_root = nullptr;
        return;
    }
    drop_crate(ptr);
}

extern void bind_crate(HIR::Crate&) asm("__real_" BIND_SYMBOL);
extern void session_bind(HIR::Crate&) asm("__wrap_" BIND_SYMBOL);
void session_bind(HIR::Crate& crate)
{
    binding = true;
    bind_crate(crate);
    binding = false;
    child_root = &crate;
}

extern void visit(HIR::Visitor*, HIR::Crate&) asm("__real_" VISIT_SYMBOL);
extern void session_visit(HIR::Visitor*, HIR::Crate&) asm("__wrap_" VISIT_SYMBOL);
void session_visit(HIR::Visitor* visitor, HIR::Crate& crate)
{
    if (!binding || !bound.count(&crate))
        visit(visitor, crate);
}

extern void sort_impls(HIR::Crate&) asm("__real_" SORT_IMPL_SYMBOL);
extern void session_sort_impls(HIR::Crate&) asm("__wrap_" SORT_IMPL_SYMBOL);
void session_sort_impls(HIR::Crate& crate)
{
    if (!prebound_sorted || crate.m_ext_crates.size() != bound.size()) {
        sort_impls(crate);
        return;
    }
    for (const auto& ec : crate.m_ext_crates) {
        if (!bound.count(ec.second.m_data.operator->())) {
            sort_impls(crate);
            return;
        }
    }
    // Single-shot child: move the pre-indexed stdlib tables directly in.
    prebound_sorted = false;
    auto saved = std::move(crate.m_ext_crates);
    crate.m_all_type_impls = std::move(prebound_root.m_all_type_impls);
    crate.m_all_trait_impls = std::move(prebound_root.m_all_trait_impls);
    crate.m_all_marker_impls = std::move(prebound_root.m_all_marker_impls);
    crate.m_inherent_method_cache = std::move(prebound_root.m_inherent_method_cache);
    sort_impls(crate);
    crate.m_ext_crates = std::move(saved);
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

// Follow only serialized filenames inside the directory monitored by the
// session. Reject ambiguous identities before binding any cross-crate pointers.
static bool preload(const std::string& dir, const HIR::Crate& crate)
{
    for (const auto& dep : crate.m_ext_crates) {
        const auto& file = dep.second.m_basename;
        if (file.size() < 6 || file.compare(file.size() - 5, 5, ".rlib") ||
            file.find('/') != std::string::npos)
            return false;
        const auto path = dir + "/" + file;
        auto it = libraries.find(path);
        if (it == libraries.end()) {
            if (access(path.c_str(), R_OK))
                return false;
            it = libraries.emplace(path, load(path)).first;
            if (!preload(dir, *it->second))
                return false;
        }
        if (it->second->m_crate_name != dep.first)
            return false;
    }
    return true;
}

static bool complete_graph(const std::string& dir)
{
    // Overrides may resolve a different crate under the same name.
    if (!std::getenv("NFCXX_SESSION_PREBIND"))
        return false;
    for (const auto& lib : libraries)
        if (!preload(dir, *lib.second))
            return false;
    std::set<RcString> names;
    for (const auto& lib : libraries)
        if (!names.insert(lib.second->m_crate_name).second)
            return false;
    return true;
}

static void prebind(const std::string& dir)
{
    const bool complete = complete_graph(dir);
    for (auto& lib : libraries) {
        auto& crate = *lib.second;
        // With an incomplete graph only dependency-free core is safe.
        if (!complete && (lib.first != dir + "/libcore.rlib" || !crate.m_ext_crates.empty()))
            continue;
        prebound_root.m_lang_items.insert(crate.m_lang_items.begin(), crate.m_lang_items.end());
        prebound_root.m_ext_crates[crate.m_crate_name].m_path = lib.first;
        prebound_root.m_ext_crates[crate.m_crate_name].m_data = std::move(lib.second);
        bound.insert(&crate);
    }
    if (bound.empty())
        return;
    bind_crate(prebound_root);
    if (complete) {
        sort_impls(prebound_root);
        prebound_sorted = true;
    }
    for (auto& dep : prebound_root.m_ext_crates)
        libraries.at(dep.second.m_path) = std::move(dep.second.m_data);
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
    prebind(dir);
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
