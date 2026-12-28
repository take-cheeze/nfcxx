#!/usr/bin/env python3
# Compile time of one source after <vector> <string> <iostream>: plain, --use_pch, fork server (docs/notes/pathb-fork-server.md).
# usage: bench.py CPFE EDG-BASE ARGV-FILE [runs]   ARGV-FILE: cpfe's options as scripts/pathb-dump.rb gives them, NUL-separated
import os, resource, shutil, statistics, subprocess, sys, tempfile, time

cpfe, base, argv_file = sys.argv[1:4]
runs = int(sys.argv[4]) if len(sys.argv) > 4 else 15
here = os.path.dirname(os.path.abspath(__file__))
work = tempfile.mkdtemp()
args = open(argv_file, "rb").read().decode().split("\0")[:-2]  # without the source
args = [f"--template_info_file={work}/used.ti" if a.startswith("--template_info_file=") else a for a in args]
for f in ["prefix.hpp", "basic.cpp", "templates.cpp", "exceptions.cpp", "main_only.cpp"]:
    shutil.copy(os.path.join(here, f), work)
open(f"{work}/stand-in.cpp", "w").close()
open(f"{work}/empty.cpp", "w").write("int main() {}\n")
pre = ["--preinclude", f"{work}/prefix.hpp"]
pch = f"{work}/prefix.pch"

def env(mode, **more):
    return dict(os.environ, NFCXX_PATHB_MODE=mode, **more)

def cpu():
    r = resource.getrusage(resource.RUSAGE_CHILDREN)
    return r.ru_utime + r.ru_stime

def one(cmd, mode, out):
    t, c = time.perf_counter(), cpu()
    with open(out, "wb") as o:
        subprocess.run(cmd, cwd=base, env=env(mode), stdout=o, stderr=subprocess.DEVNULL, check=True)
    return time.perf_counter() - t, cpu() - c

def server():
    return subprocess.Popen([cpfe] + args + pre + [f"{work}/stand-in.cpp"], cwd=base, env=env(MODE, NFCXX_FORK_SERVER="1"),
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)

def request(s, src, out):
    s.stdin.write(f"{src}\0{out}\0{work}/err\0\0".encode())
    s.stdin.flush()
    reply = s.stdout.readline()
    assert reply == b"done 0\n", reply

def med(v):
    return f"{statistics.median(v) * 1000:7.1f} ms (min {min(v) * 1000:6.1f})"

print("load before:", os.getloadavg())
one([cpfe] + args + [f"--create_pch={pch}", "--no_pch_messages"] + pre + [f"{work}/empty.cpp"], "none", f"{work}/x")
print(f"PCH: {os.path.getsize(pch) / 1e6:.1f} MB")
for MODE in ["none", "ir"]:
    # server start: the time to "ready", and the CPU of a server that serves nothing
    starts = []
    for _ in range(5):
        c, t = cpu(), time.perf_counter()
        s = server()
        assert s.stdout.readline() == b"ready\n"
        wall = time.perf_counter() - t
        s.stdin.close()
        s.wait()
        starts.append((wall, cpu() - c))
    print(f"\nmode {MODE} ({'front end only' if MODE == 'none' else 'front end + IR back end'}); "
          f"server start wall {med([w for w, _ in starts])}, cpu {med([c for _, c in starts])}")
    start_cpu = statistics.median(c for _, c in starts)
    for src in ["empty", "main_only", "basic", "templates", "exceptions"]:
        f = f"{work}/{src}.cpp"
        res = {"plain": [], "pch": [], "fork": []}
        c0 = cpu()
        s = server()
        assert s.stdout.readline() == b"ready\n"
        for i in range(runs):  # interleaved, so the load falls on all three alike
            res["plain"].append(one([cpfe] + args + pre + [f], MODE, f"{work}/plain.out"))
            res["pch"].append(one([cpfe] + args + [f"--use_pch={pch}", "--no_pch_messages"] + pre + [f], MODE, f"{work}/pch.out"))
            t = time.perf_counter()
            request(s, f, f"{work}/fork.out")
            res["fork"].append((time.perf_counter() - t, None))
        others = sum(c for k in ["plain", "pch"] for _, c in res[k])
        s.stdin.close()
        s.wait()
        fork_cpu = (cpu() - c0 - others - start_cpu) / runs  # the server's and its children's, less its start
        same = lambda k: "same" if open(f"{work}/{k}.out", "rb").read() == open(f"{work}/plain.out", "rb").read() else "DIFFERS"
        print(f"{src}.cpp (output: pch {same('pch')}, fork {same('fork')}, {os.path.getsize(work + '/plain.out')} bytes)")
        for k in ["plain", "pch"]:
            print(f"  {k:5} wall {med([w for w, _ in res[k]])}  cpu {med([c for _, c in res[k]])}")
        print(f"  fork  wall {med([w for w, _ in res['fork']])}  cpu {fork_cpu * 1000:7.1f} ms (mean)")
print("load after:", os.getloadavg())
shutil.rmtree(work)
