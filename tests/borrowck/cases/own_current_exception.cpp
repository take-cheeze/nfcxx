// A program with its own std::current_exception (lib/ehshim): the effects file's contract of it is for its callers. No error is reported
// against that contract in the program's body, which may do other things than the library's.
#include <exception>
extern "C" void *pin_current();
bool have_hooks();
namespace std {
	exception_ptr current_exception() noexcept {
		exception_ptr r;
		if (have_hooks()) *(void **)&r = pin_current();
		return r;
	}
}
