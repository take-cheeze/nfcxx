// Host <-> card transfers of the fused model's buffers beside the runtime (`plamo3_hybrid.CardGemm`, a `--host-io`
// model): run_graph holds the card through its upload, its kernels and its download, so the runtime cannot move one
// group's data while another group computes. The driver can: each buffer gets a device file of its own (as the
// runtime's buffers have), attached once to its dmabuf, and a transfer names any DDR address.
// The runtime does not tell where it put the model's pool: cd_watch notes the address of its next upload of a size.
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <link.h>
#include <linux/dma-heap.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

struct xfer {  // the driver's struct dmabuf_xfer (axl-aipu-dmabuf.h)
  uint64_t phy;
  size_t size;
  uint32_t offset;
  int handle, flags, channel;
};
static const int READ = 1, WRITE = 2, SYNC = 4;
#define DMA_ATTACH _IOWR('U', 5, int)
#define DMA_DETACH _IOWR('U', 6, int)
#define DMA_XFER _IOWR('U', 7, struct xfer *)

static size_t watch_size;
static uint64_t watch_phy;
static __thread int watching;  // only this thread's uploads

static int ioctl_hook(int fd, unsigned long cmd, ...) {
  va_list ap;
  va_start(ap, cmd);
  void *p = va_arg(ap, void *);
  va_end(ap);
  if (watching && cmd == DMA_XFER && p) {
    const xfer *x = (const xfer *)p;
    if ((x->flags & WRITE) && x->size == watch_size && !x->offset) watch_phy = x->phy;
  }
  return ioctl(fd, cmd, p);
}

static int patch(struct dl_phdr_info *i, size_t, void *to) {
  if (!strstr(i->dlpi_name, "libaxldev.so")) return 0;
  const ElfW(Dyn) *d = nullptr;
  for (int k = 0; k < i->dlpi_phnum; k++)
    if (i->dlpi_phdr[k].p_type == PT_DYNAMIC) d = (const ElfW(Dyn) *)(i->dlpi_addr + i->dlpi_phdr[k].p_vaddr);
  if (!d) return 0;
  const ElfW(Sym) *sym = nullptr;
  const char *str = nullptr;
  const ElfW(Rela) *rel[2] = {};
  size_t n[2] = {};
  for (; d->d_tag != DT_NULL; d++) {
    if (d->d_tag == DT_SYMTAB) sym = (const ElfW(Sym) *)d->d_un.d_ptr;
    if (d->d_tag == DT_STRTAB) str = (const char *)d->d_un.d_ptr;
    if (d->d_tag == DT_JMPREL) rel[0] = (const ElfW(Rela) *)d->d_un.d_ptr;
    if (d->d_tag == DT_PLTRELSZ) n[0] = d->d_un.d_val / sizeof(ElfW(Rela));
    if (d->d_tag == DT_RELA) rel[1] = (const ElfW(Rela) *)d->d_un.d_ptr;
    if (d->d_tag == DT_RELASZ) n[1] = d->d_un.d_val / sizeof(ElfW(Rela));
  }
  int done = 0;
  for (int t = 0; t < 2; t++)
    for (size_t k = 0; rel[t] && k < n[t]; k++) {
      unsigned ty = ELF64_R_TYPE(rel[t][k].r_info);
      if (ty != R_X86_64_JUMP_SLOT && ty != R_X86_64_GLOB_DAT) continue;
      if (strcmp(str + sym[ELF64_R_SYM(rel[t][k].r_info)].st_name, "ioctl")) continue;
      void **slot = (void **)(i->dlpi_addr + rel[t][k].r_offset);
      uintptr_t page = (uintptr_t)slot & ~(uintptr_t)4095;
      if (mprotect((void *)page, 4096, PROT_READ | PROT_WRITE)) return 0;
      *slot = to;  // the page stays writable: it may hold slots bound later
      done = 1;
    }
  return done;
}

extern "C" {
// From here on note the card address of this thread's next runtime upload of `size` bytes. 0: could not hook.
int cd_watch(size_t size) {
  watch_size = size;
  watch_phy = 0;
  watching = 1;
  return dl_iterate_phdr(patch, (void *)ioctl_hook);
}
// The address (0: none seen); the runtime's own ioctl is back in place.
uint64_t cd_watched() {
  watching = 0;
  dl_iterate_phdr(patch, (void *)ioctl);
  return watch_phy;
}
// The first of the cards' device files (not the links beside them); how many there are.
int cd_device(char *path, size_t size) {
  glob_t g;
  int n = 0;
  if (glob("/dev/metis-*", 0, nullptr, &g)) return 0;
  for (size_t k = 0; k < g.gl_pathc; k++) {
    struct stat st;
    if (lstat(g.gl_pathv[k], &st) || !S_ISCHR(st.st_mode) || strlen(g.gl_pathv[k]) >= size) continue;
    if (!n++) strcpy(path, g.gl_pathv[k]);
  }
  globfree(&g);
  return n;
}
// A dmabuf of at least `size` bytes (the SDK's DmaBufAllocator), or -errno.
int cd_alloc(size_t size) {
  int heap = open("/dev/dma_heap/system", O_RDWR | O_CLOEXEC);
  if (heap < 0) return -errno;
  struct dma_heap_allocation_data a = {};
  a.len = (size + 4095) & ~(size_t)4095;
  a.fd_flags = O_RDWR | O_CLOEXEC;
  int r = ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &a) < 0 ? -errno : (int)a.fd;
  close(heap);
  return r;
}
// A device file with the dmabuf attached, or -errno.
int cd_open(const char *dev, int dmabuf) {
  int fd = open(dev, O_RDWR | O_CLOEXEC);
  if (fd < 0) return -errno;
  if (ioctl(fd, DMA_ATTACH, &dmabuf) < 0) {
    int e = errno;
    close(fd);
    return -e;
  }
  return fd;
}
void cd_close(int fd) { close(fd); }
// `size` bytes between the dmabuf's start and the card's DDR address; returns when done, 0 or -errno.
int cd_xfer(int fd, uint64_t phy, size_t size, int write) {
  xfer x = {phy, size, 0, 0, (write ? WRITE : READ) | SYNC, -1};
  int r = ioctl(fd, DMA_XFER, &x);
  return r < 0 ? -errno : r;
}
}
