/* stack-at LOW PROGRAM ARGS...: run PROGRAM with its stack at an address whose low 32 bits are 128 to 900 KiB above LOW (hex):
   the program's frames, which are below its start, are above LOW as well. The kernel chooses the place, so the program is
   started, stopped before its first instruction, until it is there: one start in 5,400, about two seconds.
   For tests/mrustc/run-snapshot.sh (Linux x86-64). */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ptrace.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <unistd.h>

int main(int argc, char** argv)
{
    const unsigned from = 128u << 10, to = 900u << 10;
    if (argc < 3)
        return 2;
    const unsigned low = strtoul(argv[1], NULL, 16);
    for (int n = 0; n < 100000; n++) {
        int status;
        struct user_regs_struct regs;
        pid_t pid = fork();
        if (pid == 0) {
            if (ptrace(PTRACE_TRACEME, 0, NULL, NULL) == 0)
                execv(argv[2], argv + 2);
            _exit(127);
        }
        if (pid < 0 || waitpid(pid, &status, 0) < 0 || !WIFSTOPPED(status) || ptrace(PTRACE_GETREGS, pid, NULL, &regs)) {
            fprintf(stderr, "stack-at: cannot trace %s\n", argv[2]);
            return 126;
        }
        if ((unsigned)regs.rsp - low - from < to - from) {
            ptrace(PTRACE_DETACH, pid, NULL, NULL);
            waitpid(pid, &status, 0);
            return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
        }
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
    }
    fprintf(stderr, "stack-at: no such stack\n");
    return 126;
}
