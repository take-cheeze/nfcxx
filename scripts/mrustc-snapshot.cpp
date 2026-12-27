// Linux x86-64 mrustc that starts from a saved image of the bound standard library.
//
// A fresh mrustc spends most of its time reading core, alloc and std and binding
// their paths. This helper does that work once, saves the resulting heap and
// globals to a file, and maps the file back in later processes.
//
// The image is only meaningful to the exact executable that wrote it:
//  - the link is static and not position independent, so code, vtables and
//    globals have the same addresses in every process;
//  - the allocator below serves the compiler's own allocations from one mapping
//    at a fixed address;
//  - setup-mrustc-session.sh links the compiler's objects between two marker
//    objects, so that their writable globals are one range of .data and .bss.
// The image is taken at a point reached with fixed arguments, before mrustc
// looks at the real command line, and is keyed by everything that point
// depends on. A process whose own state at the start of main differs from the
// writer's (the hash below) never uses it.
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <new>
#include <sys/mman.h>
#include <sys/single_threaded.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <dirent.h>
#include <unistd.h>
#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

extern "C" {
void* nfcxx_snapshot_malloc(size_t);
void* nfcxx_snapshot_calloc(size_t, size_t);
void* nfcxx_snapshot_realloc(void*, size_t);
}
// mrustc's headers allocate with the C functions. As in its own objects, those
// calls belong to the image heap (see the allocator below).
#define malloc nfcxx_snapshot_malloc
#define calloc nfcxx_snapshot_calloc
#define realloc nfcxx_snapshot_realloc
#include "mrustc-prebind.hpp"
#include "target_version.hpp"
#undef malloc
#undef calloc
#undef realloc

extern "C" {
// Defined by the marker objects of setup-mrustc-session.sh.
extern char nfcxx_snapshot_data_begin[], nfcxx_snapshot_data_end[];
extern char nfcxx_snapshot_bss_begin[], nfcxx_snapshot_bss_end[];
}

// ---------------------------------------------------------------------------
// Allocator. There are two heaps:
//  - the image heap, at a fixed address, for C++ `new` and for the C allocation
//    calls of mrustc's own objects (setup-mrustc-session.sh renames those to the
//    nfcxx_snapshot_* functions below). Its contents are what an image holds;
//  - the private heap, for the C allocation calls of libc, libstdc++ and zlib.
//    Their blocks hold values of this process alone (exit handlers with mangled
//    pointers, the vDSO's link map, stdio buffers) and never enter an image.
// Blocks are never split or merged: a freed block goes on the list of its size
// class. A block is an 8-byte header followed by the payload, which is aligned
// on 16 bytes.
namespace {

const uintptr_t ARENA = 0x100000000000ull;
const size_t ARENA_SIZE = size_t(1) << 38;
const size_t PRIVATE_SIZE = size_t(1) << 34;
const size_t COMMIT_STEP = size_t(64) << 20;
const size_t PAGE = 4096;
const unsigned SMALL_CLASSES = 64;                  // 16, 32, ... 1024 bytes
const unsigned CLASSES = SMALL_CLASSES + 4 * 28;    // then four steps per doubling
const uint64_t ALIGNED = uint64_t(1) << 63;         // header of an over-aligned block
const unsigned TRIM_CLASS = SMALL_CLASSES + 4 * 8 - 1;   // freed blocks of 256 KB and more give pages back

struct Heap {
    char* base;
    char* top;         // first byte never handed out; memory from here on is zero
    char* committed;   // end of the readable and writable part
    char* limit;
    void* free[CLASSES];
    bool ready;
    bool fixed;        // the mapping is at ARENA, so an image can describe it
};
// Zero-initialised: usable from the first static constructor.
Heap heap;
// A section of its own keeps the private heap's state out of the saved globals.
Heap private_heap __attribute__((section("nfcxx_private")));
char heap_lock __attribute__((section("nfcxx_private")));
// Until the compile proper starts, freed blocks are cleared, so that an image holds no stale values.
bool compiling;

void die(const char* msg)
{
    ssize_t n = write(2, msg, strlen(msg));
    (void)n;
    _exit(125);
}

void heap_init(Heap& h)
{
    void* p = MAP_FAILED;
    if (&h == &heap) {
        void* want = reinterpret_cast<void*>(ARENA);
        p = mmap(want, ARENA_SIZE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
        if (p != MAP_FAILED && p != want) {
            // A kernel without MAP_FIXED_NOREPLACE treats the address as a hint.
            munmap(p, ARENA_SIZE);
            p = MAP_FAILED;
        }
        h.fixed = p != MAP_FAILED;
        if (h.fixed)
            h.limit = static_cast<char*>(p) + ARENA_SIZE;
    }
    for (size_t size = &h == &heap ? ARENA_SIZE : PRIVATE_SIZE; p == MAP_FAILED && size >= (size_t(1) << 30); size >>= 1) {
        p = mmap(nullptr, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p != MAP_FAILED)
            h.limit = static_cast<char*>(p) + size;
    }
    if (p == MAP_FAILED)
        die("mrustc-snapshot: cannot reserve address space\n");
    h.base = static_cast<char*>(p);
    h.committed = h.base;
    h.top = h.base + 8;
    h.ready = true;
}

// (the compiler has one thread, and the C library says whether another one was ever started)
struct Lock {
    const bool needed = !__libc_single_threaded;
    Lock() { while (needed && __atomic_test_and_set(&heap_lock, __ATOMIC_ACQUIRE)) {} }
    ~Lock() { if (needed) __atomic_clear(&heap_lock, __ATOMIC_RELEASE); }
};

// The size of a block of each class, and the class of the smallest block of at least `size` bytes.
size_t class_size(unsigned cls)
{
    if (cls < SMALL_CLASSES)
        return (cls + 1) * 16;
    unsigned i = cls - SMALL_CLASSES;
    size_t pow = size_t(1024) << (i / 4);
    return pow + (i % 4 + 1) * (pow / 4);
}
unsigned size_class(size_t size)
{
    if (size <= 1024)
        return size <= 16 ? 0 : unsigned((size + 15) / 16 - 1);
    unsigned e = 63 - __builtin_clzll(size - 1);   // 2^e < size <= 2^(e+1)
    size_t pow = size_t(1) << e;
    unsigned sub = unsigned((size - pow + pow / 4 - 1) / (pow / 4));
    return SMALL_CLASSES + (e - 10) * 4 + sub - 1;
}

void* heap_alloc(Heap& h, size_t bytes, bool zero)
{
    if (bytes > PRIVATE_SIZE)
        return nullptr;
    Lock lock;
    if (!h.ready)
        heap_init(h);
    unsigned cls = size_class(bytes + 8);
    char* block = static_cast<char*>(h.free[cls]);
    if (block) {
        memcpy(&h.free[cls], block + 8, sizeof(void*));
        if (zero)
            memset(block + 8, 0, bytes);
    } else {
        size_t size = class_size(cls);
        block = h.top;
        if (size > size_t(h.limit - block))
            return nullptr;
        h.top = block + size;
        if (h.top > h.committed) {
            size_t grow = (size_t(h.top - h.committed) + COMMIT_STEP - 1) & ~(COMMIT_STEP - 1);
            if (grow > size_t(h.limit - h.committed))
                grow = size_t(h.limit - h.committed);
            if (mprotect(h.committed, grow, PROT_READ | PROT_WRITE)) {
                h.top = block;
                return nullptr;
            }
            h.committed += grow;
        }
    }
    uint64_t header = cls;
    memcpy(block, &header, 8);
    return block + 8;
}

// The block a payload pointer belongs to, and how many bytes follow the pointer.
char* block_of(void* ptr, size_t* usable)
{
    char* p = static_cast<char*>(ptr);
    uint64_t header;
    memcpy(&header, p - 8, 8);
    size_t skip = 0;
    if (header & ALIGNED) {
        skip = size_t(header & ~ALIGNED);
        p -= skip;
        memcpy(&header, p - 8, 8);
    }
    if (usable)
        *usable = class_size(unsigned(header)) - 8 - skip;
    return p - 8;
}

Heap& owner(void* ptr)
{
    char* p = static_cast<char*>(ptr);
    return heap.ready && p >= heap.base && p < heap.limit ? heap : private_heap;
}

void heap_free(void* ptr)
{
    if (!ptr)
        return;
    Lock lock;
    Heap& h = owner(ptr);
    char* block = block_of(ptr, nullptr);
    uint64_t header;
    memcpy(&header, block, 8);
    unsigned cls = unsigned(header);
    if (!compiling)
        memset(block + 8, 0, class_size(cls) - 8);
    if (cls >= TRIM_CLASS) {
        const size_t size = class_size(cls);
        // Keep the page with the header and the list link.
        uintptr_t from = (reinterpret_cast<uintptr_t>(block) + 16 + PAGE - 1) & ~(PAGE - 1);
        uintptr_t to = (reinterpret_cast<uintptr_t>(block) + size) & ~(PAGE - 1);
        if (to > from)
            madvise(reinterpret_cast<void*>(from), to - from, MADV_DONTNEED);
    }
    memcpy(block + 8, &h.free[cls], sizeof(void*));
    h.free[cls] = block;
}

void* heap_aligned(Heap& h, size_t align, size_t bytes)
{
    if (align <= 16)
        return heap_alloc(h, bytes, false);
    if (align & (align - 1))
        return nullptr;
    char* p = static_cast<char*>(heap_alloc(h, bytes + align + 8, false));
    if (!p)
        return nullptr;
    char* q = reinterpret_cast<char*>((reinterpret_cast<uintptr_t>(p) + 8 + align - 1) & ~(align - 1));
    uint64_t header = ALIGNED | uint64_t(q - p);
    memcpy(q - 8, &header, 8);
    return q;
}

void* heap_realloc(Heap& fresh, void* p, size_t n)
{
    if (!p)
        return heap_alloc(fresh, n, false);
    if (n == 0) { heap_free(p); return nullptr; }
    size_t usable;
    block_of(p, &usable);
    if (n <= usable)
        return p;
    // A block stays in the heap it started in.
    void* q = heap_alloc(owner(p), n, false);
    if (!q)
        return nullptr;
    memcpy(q, p, usable);
    heap_free(p);
    return q;
}

void* checked(void* p)
{
    if (!p) errno = ENOMEM;
    return p;
}

// What nearly every call is: a small block of the image heap that was in use before. A free block keeps its header.
inline void* image_alloc(size_t bytes)
{
    if (__builtin_expect(bytes <= SMALL_CLASSES * 16 - 8 && __libc_single_threaded, 1)) {
        void*& list = heap.free[(bytes + 23) / 16 - 1];
        if (char* block = static_cast<char*>(list)) {
            memcpy(&list, block + 8, sizeof(void*));
            return block + 8;
        }
    }
    return heap_alloc(heap, bytes, false);
}
inline void image_free(void* ptr)
{
    char* p = static_cast<char*>(ptr);
    if (__builtin_expect(p >= heap.base && p < heap.limit && compiling && __libc_single_threaded, 1)) {
        uint64_t header;
        memcpy(&header, p - 8, 8);
        if (header < SMALL_CLASSES) {
            memcpy(p, &heap.free[header], sizeof(void*));
            heap.free[header] = p - 8;
            return;
        }
    }
    heap_free(ptr);
}

} // namespace

extern "C" {
// The C allocation functions of everything but mrustc's own objects.
void* malloc(size_t n) { return checked(heap_alloc(private_heap, n, false)); }
void* calloc(size_t n, size_t m)
{
    size_t total;
    if (__builtin_mul_overflow(n, m, &total)) { errno = ENOMEM; return nullptr; }
    return checked(heap_alloc(private_heap, total, true));
}
void* realloc(void* p, size_t n) { return checked(heap_realloc(private_heap, p, n)); }
void free(void* p) { heap_free(p); }
void* memalign(size_t align, size_t n) { return checked(heap_aligned(private_heap, align, n)); }
void* aligned_alloc(size_t align, size_t n) { return memalign(align, n); }
int posix_memalign(void** out, size_t align, size_t n)
{
    if (align < sizeof(void*) || (align & (align - 1)))
        return EINVAL;
    void* p = heap_aligned(private_heap, align, n);
    if (!p)
        return ENOMEM;
    *out = p;
    return 0;
}
void* valloc(size_t n) { return memalign(PAGE, n); }
void* pvalloc(size_t n) { return memalign(PAGE, (n + PAGE - 1) & ~(PAGE - 1)); }
size_t malloc_usable_size(void* p)
{
    if (!p)
        return 0;
    size_t usable;
    block_of(p, &usable);
    return usable;
}

// The same functions as mrustc's objects call them.
void* nfcxx_snapshot_malloc(size_t n) { return checked(image_alloc(n)); }
void* nfcxx_snapshot_calloc(size_t n, size_t m)
{
    size_t total;
    if (__builtin_mul_overflow(n, m, &total)) { errno = ENOMEM; return nullptr; }
    return checked(heap_alloc(heap, total, true));
}
void* nfcxx_snapshot_realloc(void* p, size_t n) { return checked(heap_realloc(heap, p, n)); }
}

void* operator new(size_t n)
{
    void* p = image_alloc(n);
    if (!p)
        throw std::bad_alloc();
    return p;
}
void* operator new[](size_t n) { return operator new(n); }
void* operator new(size_t n, const std::nothrow_t&) noexcept { return heap_alloc(heap, n, false); }
void* operator new[](size_t n, const std::nothrow_t&) noexcept { return heap_alloc(heap, n, false); }
void operator delete(void* p) noexcept { image_free(p); }
void operator delete[](void* p) noexcept { image_free(p); }
void operator delete(void* p, size_t) noexcept { image_free(p); }
void operator delete[](void* p, size_t) noexcept { image_free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { image_free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { image_free(p); }

// ---------------------------------------------------------------------------
// The image file.
namespace {

struct Stamp {
    uint64_t dev, ino, size, mtime, mtime_ns, ctime, ctime_ns;
};
bool stamp(const char* path, Stamp& out)
{
    struct stat st;
    if (stat(path, &st))
        return false;
    out = Stamp { uint64_t(st.st_dev), uint64_t(st.st_ino), uint64_t(st.st_size),
                  uint64_t(st.st_mtim.tv_sec), uint64_t(st.st_mtim.tv_nsec),
                  uint64_t(st.st_ctim.tv_sec), uint64_t(st.st_ctim.tv_nsec) };
    return true;
}
bool same(const Stamp& a, const Stamp& b) { return !memcmp(&a, &b, sizeof(Stamp)); }

const char MAGIC[8] = { 'n', 'f', 'c', 'x', 'x', 'm', 'r', '1' };
struct Header {
    char magic[8];
    uint64_t entry_hash;   // the writer's state at the start of main
    uint64_t key_hash;
    Stamp exe;
    uint64_t data_begin, data_size, bss_begin, bss_size;
    uint64_t arena_size;   // bytes from ARENA to the writer's heap.top
    uint64_t files, files_bytes;
    uint64_t globals_offset, arena_offset;
};
// After the header: `files` records of a Stamp, a length and a path padded to 8 bytes
// (the metadata files the image was built from), then the two global ranges, then
// the arena on a page boundary.

uint64_t mix(uint64_t h, const void* data, size_t len)
{
    const unsigned char* p = static_cast<const unsigned char*>(data);
    for (; len >= 8; p += 8, len -= 8) {
        uint64_t v;
        memcpy(&v, p, 8);
        h = (h ^ v) * 0x9e3779b97f4a7c15ull;
        h ^= h >> 29;
    }
    for (; len; ++p, --len)
        h = (h ^ *p) * 0x100000001b3ull;
    return h;
}
uint64_t mix_str(uint64_t h, const char* s) { return mix(h, s, strlen(s) + 1); }

// Hash of everything an image replaces, as it is before main has run.
uint64_t state_hash()
{
    uint64_t h = 0xcbf29ce484222325ull;
    h = mix(h, nfcxx_snapshot_data_begin, nfcxx_snapshot_data_end - nfcxx_snapshot_data_begin);
    h = mix(h, nfcxx_snapshot_bss_begin, nfcxx_snapshot_bss_end - nfcxx_snapshot_bss_begin);
    return mix(h, heap.base, heap.top - heap.base);
}

bool read_all(int fd, void* buf, size_t len, uint64_t off)
{
    char* p = static_cast<char*>(buf);
    while (len) {
        ssize_t n = pread(fd, p, len, off_t(off));
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        p += n; len -= size_t(n); off += uint64_t(n);
    }
    return true;
}
bool write_all(int fd, const void* buf, size_t len)
{
    const char* p = static_cast<const char*>(buf);
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += n; len -= size_t(n);
    }
    return true;
}

// What the command line asks for, found without allocating.
struct Request {
    const char* dir = nullptr;      // the single -L directory
    const char* target = nullptr;
    bool whole_graph = true;        // no --extern, so no crate can replace one of the graph
    bool usable = false;
};

bool has_suffix(const char* s, const char* suffix)
{
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && !strcmp(s + n - m, suffix);
}

// Only command lines of the shape the session driver accepts start from an image.
// Anything else compiles the ordinary way.
Request classify(int argc, char** argv)
{
    Request req;
    int inputs = 0, dirs = 0;
    for (int i = 1; i < argc; i++) {
        const char* arg = argv[i];
        if (arg[0] != '-') {
            if (!has_suffix(arg, ".rs")) return req;
            inputs++;
            continue;
        }
        if (!strcmp(arg, "-O") || !strcmp(arg, "-g"))
            continue;
        const char* value = i + 1 < argc ? argv[++i] : nullptr;
        if (!value)
            return req;
        if (!strcmp(arg, "-L")) { req.dir = value; dirs++; }
        else if (!strcmp(arg, "--target")) req.target = value;
        else if (!strcmp(arg, "--extern")) req.whole_graph = false;
        else if (!strcmp(arg, "--crate-type")) { if (strcmp(value, "bin")) return req; }
        else if (!strcmp(arg, "-C")) {
            if (strncmp(value, "codegen-type=", 13) && strncmp(value, "emit-depfile=", 13) &&
                strncmp(value, "emit-build-command=", 19))
                return req;
        }
        else if (!strcmp(arg, "-Z")) {
            // The borrow checker's (scripts/mrustc-borrowck.rb): they act on the program, after the library is bound.
            if (strcmp(value, "disable-mir-opt") && strcmp(value, "dump-hir") && strcmp(value, "dump-ast"))
                return req;
        }
        else if (strcmp(arg, "-o") && strcmp(arg, "--edition") && strcmp(arg, "--cfg") &&
                 strcmp(arg, "--crate-name") && strcmp(arg, "--crate-tag"))
            return req;
    }
    if (inputs != 1 || dirs != 1 || req.dir[0] != '/' || getenv("MRUSTC_LIBDIR"))
        return req;
    const char* off = getenv("NFCXX_MRUSTC_SNAPSHOT");
    if (off && !strcmp(off, "0"))
        return req;
    req.usable = true;
    return req;
}

// Variables the driver sets for its own tools. mrustc does not read them.
bool driver_variable(const char* entry)
{
    // (and the three of the callee-first inliner, which the compiler reads after the image is in place)
    for (const char* name : {"MRUSTC=", "MRUSTC_STD=", "MRUSTC_AS=", "MRUSTC_PARTIAL_LD=", "MRUSTC_NFCC_KEEP=",
                             "MRUSTC_MONOMIR_OWN=", "MRUSTC_MONOMIR_VECTORIZE=", "MRUSTC_MONOMIR_BSF=",
                             "MRUSTC_INSTANCE_CACHE=", "MRUSTC_INSTANCE_STATS=", "MRUSTC_INLINE_ORDER="})
        if (!strncmp(entry, name, strlen(name)))
            return true;
    return false;
}

extern "C" char** environ;
uint64_t key_hash(const Request& req)
{
    uint64_t h = mix_str(0x84222325cbf29ce4ull, req.dir);
    h = mix_str(h, req.target ? req.target : "");
    h = mix_str(h, req.whole_graph ? "whole" : "core");
    // Any other compiler variable (the target version, debugging switches) gets its own image.
    for (char** e = environ; *e; e++)
        if (!strncmp(*e, "MRUSTC_", 7) && !driver_variable(*e))
            h = mix_str(h, *e);
    return h;
}

// The instance cache of the callee-first inliner (mrustc's mir/optimise.cpp reads MRUSTC_INSTANCE_CACHE): the
// optimised MIR of the library instances the last build used. It holds for one image, one compiler and one set of
// options, so the file is named after the image with a hash of the other two, and the files of an image that had to
// be prepared again are removed. NFCXX_MRUSTC_INSTANCES=0 turns it off; a path given by the caller is kept.
//
// The compiler keeps the instances of one build in a file, so each source has its own (<image>.<options>.<source>.inst):
// with one for all, two programs built in turn dropped each other's. The file without a source has what the last build
// that added an instance left, and a source seen for the first time starts from that.
std::string instances_shared, instances_own;
struct stat instances_before;
const size_t INSTANCE_FILES = 64;   // for one image; the oldest go first

void link_instances(const std::string& from, const std::string& to)
{
    // (the sum goes first and comes last: a file with another one's sum is not read)
    const std::string tmp = to + ".tmp" + std::to_string(long(getpid()));
    unlink((to + ".sum").c_str());
    if (!link(from.c_str(), tmp.c_str()) && !rename(tmp.c_str(), to.c_str())) {
        unlink(tmp.c_str());   // (a rename onto the same file leaves both names)
        if (!link((from + ".sum").c_str(), tmp.c_str()))
            rename(tmp.c_str(), (to + ".sum").c_str());
    }
    unlink(tmp.c_str());
}

void drop_old_instances(const std::string& dir, const std::string& base)
{
    std::vector<std::pair<int64_t, std::string>> files;
    if (DIR* d = opendir(dir.c_str())) {
        while (const dirent* e = readdir(d)) {
            const std::string name = e->d_name, path = dir + "/" + name;
            struct stat st;
            if (!name.compare(0, base.size() + 1, base + ".") && has_suffix(name.c_str(), ".inst") && !stat(path.c_str(), &st))
                files.emplace_back(int64_t(st.st_mtime), path);
        }
        closedir(d);
    }
    if (files.size() < INSTANCE_FILES)
        return;
    std::sort(files.begin(), files.end());
    for (size_t i = 0; i <= files.size() - INSTANCE_FILES; i++) {
        unlink((files[i].second + ".sum").c_str());
        unlink(files[i].second.c_str());
    }
}

// After the compile: what it added is what a new source starts from.
void share_instances()
{
    struct stat st;
    if (instances_own.empty() || stat(instances_own.c_str(), &st) ||
        (st.st_ino == instances_before.st_ino && st.st_dev == instances_before.st_dev))
        return;
    link_instances(instances_own, instances_shared);
}

void instance_cache(const char* image, bool restored, const Stamp& exe, uint64_t entry, int argc, char** argv)
{
    const char* off = getenv("NFCXX_MRUSTC_INSTANCES");
    if (getenv("MRUSTC_INSTANCE_CACHE") || (off && !strcmp(off, "0")))
        return;
    const char* slash = strrchr(image, '/');
    if (!slash)
        return;
    const std::string dir(image, slash - image), base(slash + 1);
    if (!restored) {
        if (DIR* d = opendir(dir.c_str())) {
            while (const dirent* e = readdir(d)) {
                const std::string name = e->d_name;
                if (name.size() > base.size() + 5 && !name.compare(0, base.size() + 1, base + ".") &&
                    (has_suffix(name.c_str(), ".inst") || has_suffix(name.c_str(), ".inst.sum")))
                    unlink((dir + "/" + name).c_str());
            }
            closedir(d);
        }
    }
    uint64_t h = mix(entry, &exe, sizeof exe), source = 0;
    for (int i = 1; i < argc; i++) {
        // (not the source and the output: the instances are the libraries')
        if (!strcmp(argv[i], "-o")) { i++; continue; }
        if (has_suffix(argv[i], ".rs")) {
            char cwd[PATH_MAX];
            if (argv[i][0] != '/' && getcwd(cwd, sizeof cwd))
                source = mix_str(source, cwd);
            source = mix_str(source, argv[i]);
            continue;
        }
        h = mix_str(h, argv[i]);
    }
    char name[48];
    snprintf(name, sizeof name, ".%016llx.inst", (unsigned long long)h);
    instances_shared = std::string(image) + name;
    snprintf(name, sizeof name, ".%016llx.%016llx.inst", (unsigned long long)h, (unsigned long long)source);
    instances_own = std::string(image) + name;
    if (stat(instances_own.c_str(), &instances_before)) {
        drop_old_instances(dir, base);
        link_instances(instances_shared, instances_own);
        if (stat(instances_own.c_str(), &instances_before))
            memset(&instances_before, 0, sizeof instances_before);
    }
    setenv("MRUSTC_INSTANCE_CACHE", instances_own.c_str(), 1);
}

bool image_path(const Request& req, uint64_t key, char* out, size_t cap, const char* suffix)
{
    const char* dir = getenv("NFCXX_MRUSTC_SNAPSHOT_DIR");
    int n = dir && dir[0] == '/' ? snprintf(out, cap, "%s/%016llx.image%s", dir, (unsigned long long)key, suffix)
                                 : snprintf(out, cap, "%s/nfcxx-snapshot/%016llx.image%s", req.dir, (unsigned long long)key, suffix);
    return n > 0 && size_t(n) < cap;
}

// Replace this process's compiler state with the image. Returns false, having changed
// nothing, when the image is missing or does not describe this process.
bool restore(const char* path, uint64_t entry, uint64_t key, const Stamp& exe)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    Header h;
    char records[1 << 16];
    bool ok = read_all(fd, &h, sizeof h, 0) && !memcmp(h.magic, MAGIC, 8) && h.entry_hash == entry &&
              h.key_hash == key && same(h.exe, exe) &&
              h.data_begin == uint64_t(reinterpret_cast<uintptr_t>(nfcxx_snapshot_data_begin)) &&
              h.data_size == uint64_t(nfcxx_snapshot_data_end - nfcxx_snapshot_data_begin) &&
              h.bss_begin == uint64_t(reinterpret_cast<uintptr_t>(nfcxx_snapshot_bss_begin)) &&
              h.bss_size == uint64_t(nfcxx_snapshot_bss_end - nfcxx_snapshot_bss_begin) &&
              h.files_bytes <= sizeof records && h.arena_size >= uint64_t(heap.top - heap.base) &&
              h.arena_size <= ARENA_SIZE && h.arena_offset % PAGE == 0;
    struct stat st;
    ok = ok && !fstat(fd, &st) && uint64_t(st.st_size) >= h.arena_offset + h.arena_size &&
         read_all(fd, records, h.files_bytes, sizeof h);
    // Every metadata file must be the one the image was built from.
    const char* p = records;
    const char* end = records + (ok ? h.files_bytes : 0);
    for (uint64_t i = 0; ok && i < h.files; i++) {
        Stamp want, have;
        uint64_t len;
        if (size_t(end - p) < sizeof want + 8) { ok = false; break; }
        memcpy(&want, p, sizeof want);
        memcpy(&len, p + sizeof want, 8);
        p += sizeof want + 8;
        if (len == 0 || len > size_t(end - p) || p[len - 1] != '\0') { ok = false; break; }
        ok = stamp(p, have) && same(want, have);
        p += (len + 7) & ~uint64_t(7);
    }
    if (!ok) {
        close(fd);
        return false;
    }
    // From here on a failure leaves a mixed state, so it ends the process.
    char* committed = heap.committed;
    size_t mapped = (h.arena_size + PAGE - 1) & ~(PAGE - 1);
    if (mmap(heap.base, mapped, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED, fd, off_t(h.arena_offset)) == MAP_FAILED)
        die("mrustc-snapshot: cannot map the image\n");
    if (!read_all(fd, nfcxx_snapshot_data_begin, h.data_size, h.globals_offset) ||
        !read_all(fd, nfcxx_snapshot_bss_begin, h.bss_size, h.globals_offset + h.data_size))
        die("mrustc-snapshot: cannot read the image\n");
    close(fd);
    // `heap` now has the writer's values. Make the same part of the arena writable.
    if (heap.committed > committed &&
        mprotect(committed, size_t(heap.committed - committed), PROT_READ | PROT_WRITE))
        die("mrustc-snapshot: cannot extend the heap\n");
    return true;
}

// True when a word of [from, to) could be a pointer to memory of this process alone: the
// private heap or the stack. Both lie where no small integer or hash is likely to point.
// (Of the private heap only what it has handed out: no pointer goes further, and the whole 16 GiB reservation covers values
// that are none, two 32-bit fields such as 0x7f01:0 in about one of a hundred processes.)
extern "C" void* __libc_stack_end;
bool refers_to_process(const char* from, const char* to)
{
    char local;
    const uintptr_t ranges[2][2] = {
        { reinterpret_cast<uintptr_t>(private_heap.base), reinterpret_cast<uintptr_t>(private_heap.top) + 1 },
        { reinterpret_cast<uintptr_t>(&local) - (size_t(1) << 20), reinterpret_cast<uintptr_t>(__libc_stack_end) + (size_t(1) << 20) },
    };
    for (const char* p = from; p + 8 <= to; p += 8) {
        uintptr_t v;
        memcpy(&v, p, 8);
        for (const auto& r : ranges)
            if (v >= r[0] && v < r[1]) {
                char msg[160];
                int n = snprintf(msg, sizeof msg, "mrustc-snapshot: %p holds %p (%s)\n", static_cast<const void*>(p),
                                 reinterpret_cast<void*>(v), &r == &ranges[0] ? "private heap" : "stack");
                ssize_t w = write(2, msg, size_t(n));
                (void)w;
                return true;
            }
    }
    return false;
}

// Set for the process that prepares an image again: it writes the image and compiles nothing. The value counts these: the
// second can have such a stack as well, and a state that is refused three times has a pointer.
const char AGAIN[] = "NFCXX_MRUSTC_SNAPSHOT_AGAIN";

// Write the current state to `path`. Runs in a forked child, which sees a frozen copy.
// `refused`: the state has what looks like an address of this process.
bool save(const char* path, const char* tmp, uint64_t entry, uint64_t key, const Stamp& exe,
          const std::vector<std::pair<std::string, Stamp>>& files, bool& refused)
{
    std::string records;
    for (const auto& f : files) {
        uint64_t len = f.first.size() + 1;
        records.append(reinterpret_cast<const char*>(&f.second), sizeof(Stamp));
        records.append(reinterpret_cast<const char*>(&len), 8);
        records.append(f.first.c_str(), len);
        records.append((8 - len % 8) % 8, '\0');
    }
    Header h;
    memset(&h, 0, sizeof h);
    memcpy(h.magic, MAGIC, 8);
    h.entry_hash = entry;
    h.key_hash = key;
    h.exe = exe;
    h.data_begin = uint64_t(reinterpret_cast<uintptr_t>(nfcxx_snapshot_data_begin));
    h.data_size = uint64_t(nfcxx_snapshot_data_end - nfcxx_snapshot_data_begin);
    h.bss_begin = uint64_t(reinterpret_cast<uintptr_t>(nfcxx_snapshot_bss_begin));
    h.bss_size = uint64_t(nfcxx_snapshot_bss_end - nfcxx_snapshot_bss_begin);
    h.arena_size = uint64_t(heap.top - heap.base);
    h.files = files.size();
    h.files_bytes = records.size();
    h.globals_offset = sizeof h + records.size();
    h.arena_offset = (h.globals_offset + h.data_size + h.bss_size + PAGE - 1) & ~uint64_t(PAGE - 1);
    std::string pad(h.arena_offset - (h.globals_offset + h.data_size + h.bss_size), '\0');
    size_t arena = (h.arena_size + PAGE - 1) & ~(PAGE - 1);   // the tail of the last page is zero

    // An image must stand on its own. A pointer out of it would dangle in the next process,
    // so a compiler change that introduces one costs the speedup, not correctness.
    // (Not each is one. The padding of a copied object keeps what the stack had there, and the upper half of an old stack
    // address with a 0 or a float below it is 0x7ffc00000000 or 0x7ffc3f800000: when the kernel puts the stack beside one of
    // these, about once in a thousand processes, it is in the range. Another process has another stack, see __wrap_main.)
    if (refers_to_process(nfcxx_snapshot_data_begin, nfcxx_snapshot_data_end) ||
        refers_to_process(nfcxx_snapshot_bss_begin, nfcxx_snapshot_bss_end) ||
        refers_to_process(heap.base, heap.top)) {
        const char msg[] = "mrustc-snapshot: the prepared state refers to this process, no image written\n";
        ssize_t n = write(2, msg, sizeof msg - 1);
        (void)n;
        refused = true;
        return false;
    }
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0)
        return false;
    bool ok = write_all(fd, &h, sizeof h) && write_all(fd, records.data(), records.size()) &&
              write_all(fd, nfcxx_snapshot_data_begin, h.data_size) &&
              write_all(fd, nfcxx_snapshot_bss_begin, h.bss_size) &&
              write_all(fd, pad.data(), pad.size()) && write_all(fd, heap.base, arena);
    ok = !close(fd) && ok;
    if (ok && rename(tmp, path))
        ok = false;
    if (!ok)
        unlink(tmp);
    return ok;
}

// One line per compile in the file NFCXX_MRUSTC_SNAPSHOT_LOG names, for tests and for finding
// out why a build was slow: `restored`, `prepared` (the libraries were loaded and bound here)
// or `direct` (the command line is not one an image serves).
void report(const char* what, const char* path)
{
    const char* log = getenv("NFCXX_MRUSTC_SNAPSHOT_LOG");
    if (!log || !*log)
        return;
    char line[PATH_MAX + 64];
    int n = snprintf(line, sizeof line, "mrustc-snapshot %s %s\n", what, path);
    int fd = open(log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0 || n <= 0)
        return;
    write_all(fd, line, size_t(n) < sizeof line ? size_t(n) : sizeof line - 1);
    close(fd);
}

// The link order must have put this file's and the compiler's globals between the markers.
bool markers_enclose(const void* bss, const void* data)
{
    const char* b = static_cast<const char*>(bss);
    const char* d = static_cast<const char*>(data);
    return nfcxx_snapshot_bss_begin < b && b < nfcxx_snapshot_bss_end &&
           nfcxx_snapshot_data_begin < d && d < nfcxx_snapshot_data_end;
}

// ---------------------------------------------------------------------------
// The two passes over mrustc's main.

enum class Pass { Direct, Prepare, Compile };
Pass pass = Pass::Direct;
bool prepared;                 // the standard library is loaded and bound (also true in a restored process)
bool expand_ready;
std::string* prepared_target;  // the target Target_SetCfg ran for
const char* prepare_dir;
struct Prepared {};

} // namespace

// GNU ld redirects the calls in mrustc's objects (--wrap). The names are the
// Itanium manglings of the pinned compiler's functions; setup-mrustc-session.sh
// checks that each one is still referenced.
extern AST::Crate real_parse(std::string, AST::Edition) asm("__real_" PARSE_SYMBOL);
extern AST::Crate wrap_parse(std::string, AST::Edition) asm("__wrap_" PARSE_SYMBOL);
AST::Crate wrap_parse(std::string file, AST::Edition edition)
{
    if (pass != Pass::Prepare)
        return real_parse(std::move(file), edition);
    preload_std(prepare_dir);
    throw Prepared();
}

extern void real_expand_init() asm("__real__Z11Expand_Initv");
extern void wrap_expand_init() asm("__wrap__Z11Expand_Initv");
void wrap_expand_init()
{
    if (!expand_ready)
        real_expand_init();
    expand_ready = true;
}

#define STRING_MANGLED "NSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE"
extern void real_target(const std::string&) asm("__real__Z13Target_SetCfgRK" STRING_MANGLED);
extern void wrap_target(const std::string&) asm("__wrap__Z13Target_SetCfgRK" STRING_MANGLED);
void wrap_target(const std::string& name)
{
    if (prepared_target && *prepared_target == name)
        return;
    if (prepared) {
        // The image was keyed by the target argument, so this cannot happen.
        std::cerr << "mrustc-snapshot: target changed after the standard library was bound\n";
        exit(1);
    }
    real_target(name);
    if (pass == Pass::Prepare)
        prepared_target = new std::string(name);
}

extern ::std::multimap< ::std::string, ::std::string> g_cfg_values;
extern void real_cfg_value(std::string, std::string) asm("__real__Z12Cfg_SetValue" STRING_MANGLED "S4_");
extern void wrap_cfg_value(std::string, std::string) asm("__wrap__Z12Cfg_SetValue" STRING_MANGLED "S4_");
void wrap_cfg_value(std::string name, std::string value)
{
    // main's setup runs in both passes. Keep one copy of what it sets.
    if (prepared) {
        auto range = g_cfg_values.equal_range(name);
        for (auto it = range.first; it != range.second; ++it)
            if (it->second == value)
                return;
    }
    real_cfg_value(std::move(name), std::move(value));
}

using CfgCallback = std::function<bool(const std::string&)>;
extern void real_cfg_cb(std::string, CfgCallback) asm("__real__Z14Cfg_SetValueCb" STRING_MANGLED "St8functionIFbRKS4_EE");
extern void wrap_cfg_cb(std::string, CfgCallback) asm("__wrap__Z14Cfg_SetValueCb" STRING_MANGLED "St8functionIFbRKS4_EE");
void wrap_cfg_cb(std::string name, CfgCallback cb)
{
    // main's feature callback refers to its own frame. The compile pass registers it.
    if (pass == Pass::Prepare && name == "feature")
        return;
    real_cfg_cb(std::move(name), std::move(cb));
}

// A static program's start-up code (crtbeginT.o) registers the whole of .eh_frame with the unwinder, which then reads it
// all at the start and sorts it at the first throw: 1 to 2 ms of each compile. The link asks for a sorted table instead
// (--eh-frame-hdr), which the unwinder searches when nothing is registered.
extern "C" void __wrap___register_frame_info(const void*, void*) {}
extern "C" void* __wrap___deregister_frame_info(const void*) { return nullptr; }

extern "C" int __real_main(int, char**);
extern "C" int __wrap_main(int argc, char** argv)
{
    const Request req = classify(argc, argv);
    Stamp exe;
    char path[PATH_MAX], tmp[PATH_MAX], probe[PATH_MAX];
    bool usable = req.usable && heap.fixed && stamp("/proc/self/exe", exe) && markers_enclose(&heap, &gTargetVersion);
    uint64_t key = 0, entry = 0;
    if (usable) {
        key = key_hash(req);
        usable = image_path(req, key, path, sizeof path, "") &&
                 snprintf(tmp, sizeof tmp, "%s.%ld", path, long(getpid())) < int(sizeof tmp);
        // Without the three libraries there is nothing to prepare, and mrustc reports the problem itself.
        for (const char* name : {"libcore.rlib.hir", "liballoc.rlib.hir", "libstd.rlib.hir"})
            usable = usable && snprintf(probe, sizeof probe, "%s/%s", req.dir, name) < int(sizeof probe) &&
                     !access(probe, R_OK);
    }
    const char* const attempt = getenv(AGAIN);
    const bool again = attempt != nullptr;
    if (again && !usable)
        return 1;
    if (usable) {
        entry = state_hash();
        const bool restored = restore(path, entry, key, exe);
        if (again && restored)
            return 0;   // (another build has made it)
        if (!again)
            report(restored ? "restored" : "prepared", path);
        if (!restored) {
            // Run main up to the parser with only the arguments the libraries depend on.
            const time_t started = time(nullptr);
            char* args[8] = { argv[0], const_cast<char*>("nfcxx-snapshot.rs"), const_cast<char*>("-L"),
                              const_cast<char*>(req.dir) };
            int nargs = 4;
            if (req.target) {
                args[nargs++] = const_cast<char*>("--target");
                args[nargs++] = const_cast<char*>(req.target);
            }
            prepare_dir = req.dir;
            prebind_whole_graph = req.whole_graph;
            pass = Pass::Prepare;
            bool reached = false;
            // The phase lines of this pass would only repeat those of the compile.
            std::cout.flush();
            int out = dup(1), null = open("/dev/null", O_WRONLY | O_CLOEXEC);
            if (out >= 0 && null >= 0)
                dup2(null, 1);
            try {
                int rc = __real_main(nargs, args);
                (void)rc;
            } catch (const Prepared&) {
                reached = true;
            }
            std::cout.flush();
            if (out >= 0 && null >= 0)
                dup2(out, 1);
            if (out >= 0) close(out);
            if (null >= 0) close(null);
            if (!reached) {
                std::cerr << "mrustc-snapshot: the compiler did not reach its parser\n";
                return 1;
            }
            prepare_dir = nullptr;
            prepared = true;
            pass = Pass::Compile;
            // A file changed while it was being read may not match its stamp.
            std::vector<std::pair<std::string, Stamp>> files;
            bool stable = true;
            for (const auto& lib : libraries) {
                Stamp st;
                const std::string file = lib.first + ".hir";
                stable = stable && stamp(file.c_str(), st) && time_t(st.mtime) + 2 < started;
                files.emplace_back(file, st);
            }
            const char* dir_end = strrchr(path, '/');
            const std::string dir(path, dir_end - path);
            if (stable && (mkdir(dir.c_str(), 0755) == 0 || errno == EEXIST)) {
                std::cout.flush();
                // The child sees this moment's memory however long the write takes.
                pid_t child = fork();
                const bool wait = getenv("NFCXX_MRUSTC_SNAPSHOT_WAIT") != nullptr;
                if (child == 0) {
                    // Do not hold the caller's pipes open. A waiting caller sees the diagnostics.
                    int null = open("/dev/null", O_RDWR);
                    for (int fd = 0; fd < (wait ? 2 : 3) && null >= 0; fd++)
                        dup2(null, fd);
                    for (int fd = 3; fd < 256; fd++)
                        close(fd);
                    bool refused = false;
                    if (save(path, tmp, entry, key, exe, files, refused))
                        _exit(0);
                    if (refused && (!again || !strcmp(attempt, "1")) && !setenv(AGAIN, again ? "2" : "1", 1))
                        execv("/proc/self/exe", argv);
                    _exit(1);
                }
                if (child > 0 && wait) {
                    int status;
                    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
                }
            }
            if (again)
                _exit(0);
        }
        pass = Pass::Compile;
        instance_cache(path, restored, exe, entry, argc, argv);
    } else {
        report("direct", "-");
    }
    compiling = true;
    int rc = __real_main(argc, argv);
    share_instances();
    // Crates the program did not use are left to the kernel, like the bound graph.
    for (auto& lib : libraries)
        new HIR::CratePtr(std::move(lib.second));
    // The files are complete. The end of a process with an image of this size takes several milliseconds more, which a caller
    // that gives a descriptor here does not wait for. (A failure is the exit status's to tell.)
    const char* done = getenv("NFCXX_MRUSTC_DONE_FD");
    if (rc == 0 && done && *done && std::cout.flush())
        write_all(atoi(done), "0\n", 2);
    return rc;
}
