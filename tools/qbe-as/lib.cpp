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
#ifdef __APPLE__
		as.format = Format::MACHO;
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
