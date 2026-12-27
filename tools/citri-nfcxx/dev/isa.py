"""Reads what RADV prints for one pipeline (isa.sh) and tells registers, selects, and the instructions of one pass of each loop.

A pass counts both sides of a branch by half, which is exact where they are alike, and an inner loop as one pass of its own: multiply by its
trips, which are not in the code. Without s_delay_alu and s_waitcnt.
"""

import functools
import re
import sys


def blocks(text):
    found, current = [], None
    for line in text[text.rindex("\ndisasm:") :].split("\n"):
        if m := re.match(r"BB(\d+):", line):
            current = (int(m[1]), [])
            found.append(current)
        elif current and (m := re.match(r"\s+((?:s|v|ds|global|scratch|buffer|flat)_\w+)(.*)", line)):
            current[1].append((m[1], m[2]))
    return found


def main(name, text):
    code = blocks(text)
    at = {number: i for i, (number, _) in enumerate(code)}
    following, weight, ends = [], [], {}
    for i, (_, instructions) in enumerate(code):
        targets, falls = [], True
        for op, rest in instructions:
            if "branch" in op and (m := re.search(r"BB(\d+)", rest)):
                targets.append(at[int(m[1])])
            falls = falls and op not in ("s_branch", "s_endpgm")
        if falls and i + 1 < len(code):
            targets.append(i + 1)
        following.append(targets)
        weight.append(sum(not op.startswith(("s_delay", "s_waitcnt")) for op, _ in instructions))
        for t in targets:
            if t <= i:
                ends[t] = max(ends.get(t, 0), i)

    def one_pass(head):
        @functools.lru_cache(None)
        def cost(i):
            if i != head and i in ends:   # an inner loop, then what follows it
                return one_pass(i) + (cost(ends[i] + 1) if ends[i] < ends[head] else 0)
            onward = [cost(t) for t in following[i] if i < t <= ends[head]]
            return weight[i] + (sum(onward) / len(onward) if onward else 0)

        return cost(head)

    everything = [op for _, instructions in code for op, _ in instructions]
    selects = sum(op.startswith(("v_cndmask", "s_cselect", "v_dual_cndmask")) for op in everything)
    stats = ", ".join(f"{k} {v}" for k, v in re.findall(r"^STAT (.*) (\d+)$", text, re.M))
    print(f"{name}\n  {stats}\n  {sum(weight)} instructions, {selects} selects; a pass of each loop: {[round(one_pass(h)) for h in sorted(ends)]}")


sys.setrecursionlimit(10000)
main(sys.argv[1], sys.stdin.read())
