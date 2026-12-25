// qbe-as as a library (see libqbe-as.h).
#include "libqbe-as.h"
#include "qbe-as.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>

unsigned char *qbe_as_object(const char *text, size_t len, const char *name, size_t *n, char *err, size_t nerr) {
	try {
		std::string src(text, len), out;
		Asm as;
		as.input = name;
#if defined __APPLE__ || defined PATHB_JIT_MACHO
		as.format = Format::MACHO;
#endif
#ifdef PATHB_JIT
		as.compact_frames = false; // (they are for the linker, which it has not)
#endif
		if (!as.assemble(src, out)) {
			snprintf(err, nerr, "%s", out.c_str());
			return nullptr;
		}
		auto *b = (unsigned char *)malloc(out.size());
		if (!b) {
			snprintf(err, nerr, "%s: no memory", name);
			return nullptr;
		}
		memcpy(b, out.data(), out.size());
		*n = out.size();
		return b;
	} catch (const std::exception &e) {
		snprintf(err, nerr, "%s: %s", name, e.what());
		return nullptr;
	}
}
