// Linux helper for a single edit session. The parent never parses user code.
// Children get private copies of the deserialized libraries via fork().
#include <cerrno>
#include <sys/wait.h>
#include "mrustc-prebind.hpp"

extern AST::Crate parse(std::string, AST::Edition) asm("__real_" PARSE_SYMBOL);
extern AST::Crate session(std::string, AST::Edition) asm("__wrap_" PARSE_SYMBOL);
AST::Crate session(std::string file, AST::Edition edition)
{
    const auto* env = std::getenv("MRUSTC_STD");
    if (!env || !*env) {
        std::cerr << "Use scripts/mrustc-session.rb to start the compiler\n";
        _exit(1);
    }
    prebind_whole_graph = std::getenv("NFCXX_SESSION_PREBIND") != nullptr;
    preload_std(env);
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
