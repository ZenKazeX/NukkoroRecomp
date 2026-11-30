"""Every wait point retired from the shared list must belong to a loop the REFERENCE build can no longer run.

extract/wait-points-retired.txt removes a back edge from extract/wait-points.txt for every build. That is only sound when the
loop's function is gone from every build: a native owner in extract/native-owners.txt (the generator emits a thunk, not the body),
pruned from the reference build's liveness set (recomp_pruned.csv of a SHADOW_RENDER_LIFTED=OFF tree), or unreachable by static
closure (every bl / branch / materialisation / data word of it sits in a function that is itself owned, pruned or unreachable).
A guest loop that can still run without its wait point never advances the game clock: strict mode B hung that way at
0x804954CC (2026-11-09) after a lifted-only owner retired the shared rows. Rows for lifted-only owners belong in
extract/wait-points-retired-lifted.txt.

Data words: closure_proof counts every function that materialises an address up to 0x40 bytes before the word as a consumer of
the table the word sits in. When one of those materialisations is the base of a compiler switch dispatch (cmplwi rI,N / bgt
before it; lwzx through it, mtctr, bctr after it) and the word lies inside that table's N+1 entries, the word is that switch's
case target: consumers that materialise an address BEFORE the switch table's base are dropped (a switch table is a data object
of its own, so an object that starts before it ends at its base). Example: 0x8051E4CC is case 2 of LandALoadMananger::Exec
0x800466B4's 13-entry table at 0x8051E4C4; the two vtables just before it (0x8051E4A4 / 0x8051E4B4, stored by 0x80045FDC /
0x8004625C) are not its consumers.

Limits (closure_proof.py's): pointers held in registers, std-function slots and non-constant address arithmetic are not seen;
a function without any caller, materialisation or data word counts as unreachable (an entry point would be listed as a root).

  retired_wait_reach.py --pruned <reference recomp_pruned.csv> [--retired extract/wait-points-retired.txt]
"""
import argparse
import csv
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import closure_proof  # noqa: E402


def read_sites(path):
    out = []
    for line in open(path, encoding="utf-8"):
        m = re.match(r"\s*0x([0-9A-Fa-f]{8})\b", line)
        if m:
            out.append(int(m.group(1), 16))
    return out


def switch_table(img, ma):
    """(base, end) when the instruction at `ma` completes the base of a switch dispatch, else None.

    Shape (MWCC): cmplwi crN,rI,N ; bgt crN,default ; ... ; lis rB,hi ; ... ; addi rB,rB,lo (= ma) ; lwzx rT,rB,rX
    (or rX,rB) ; mtctr rT ; bctr, with at most 8 instructions between the bgt and `ma` and at most 3 between `ma` and the
    lwzx. The table has N+1 entries."""
    w = img.read32(ma)
    if w is None:
        return None
    op = w >> 26
    if op == 14:                                   # addi rD,rA,SIMM
        rb = (w >> 21) & 31
        lo = w & 0xFFFF
    elif op == 24:                                 # ori rA,rS,UIMM
        rb = (w >> 16) & 31
        lo = None
    else:
        return None
    # forward: lwzx through rb, then mtctr of the loaded register, then bctr
    for k in range(1, 5):
        x = img.read32(ma + 4 * k)
        if x is None:
            return None
        if x >> 26 == 31 and ((x >> 1) & 0x3FF) == 23 and rb in (((x >> 16) & 31), ((x >> 11) & 31)):
            rt = (x >> 21) & 31
            if img.read32(ma + 4 * (k + 1)) != (0x7C0903A6 | (rt << 21)) or img.read32(ma + 4 * (k + 2)) != 0x4E800420:
                return None
            break
    else:
        return None
    # backward: cmplwi crN,rI,N immediately followed by bgt crN
    for k in range(1, 10):
        c = img.read32(ma - 4 * k)
        b = img.read32(ma - 4 * k + 4)
        if c is None or b is None:
            return None
        if c >> 26 == 10 and not (c >> 21) & 1:   # cmpli, L=0
            crf = (c >> 23) & 7
            if b >> 26 == 16 and ((b >> 21) & 31) == 12 and ((b >> 16) & 31) == crf * 4 + 1:   # bgt crN
                hi = None
                for j in range(1, 10):             # the lis that pairs with `ma`
                    l = img.read32(ma - 4 * j)
                    if l >> 26 == 15 and ((l >> 16) & 31) == 0 and ((l >> 21) & 31) == rb:
                        hi = (l & 0xFFFF) << 16
                        break
                if hi is None:
                    return None
                if lo is None:                     # ori: unsigned low half
                    base = hi | (w & 0xFFFF)
                else:                              # addi: signed low half
                    base = (hi + (lo - 0x10000 if lo & 0x8000 else lo)) & 0xFFFFFFFF
                return base, base + 4 * ((c & 0xFFFF) + 1)
            return None
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--pruned", required=True)
    ap.add_argument("--retired", default=os.path.join(closure_proof.ROOT, "extract", "wait-points-retired.txt"))
    a = ap.parse_args()
    pruned = {int(r["address"], 16) for r in csv.DictReader(open(a.pruned, encoding="utf-8"))}
    cl = closure_proof.Closure(pruned)
    cl.owned = closure_proof.owner_set("extract/native-owners.txt")  # the lifted-only rows do not own the reference build's bodies
    cl.lowered = set()
    roots = set(read_sites(os.path.join(closure_proof.ROOT, "extract", "liveness-roots.txt")))  # the reference build's seeds
    memo = {}

    def can_run(fa, stack=()):
        """(True, why) when something live can enter function fa."""
        if fa in memo:
            return memo[fa]
        if fa in cl.owned or fa in pruned:
            memo[fa] = (False, "owned/pruned")
            return memo[fa]
        if fa in stack:
            return (False, "cycle")
        if fa in roots:
            memo[fa] = (True, "liveness root")
            return memo[fa]
        res = cl.query(fa)
        for key in ("bl", "branch", "mat"):
            for site, st, caller in res[key]:
                if st in ("OWNED", "PRUNED"):
                    continue
                if caller is None or caller == fa:
                    continue
                ok, why = can_run(caller, stack + (fa,))
                if ok:
                    memo[fa] = (True, "%s 0x%08X in 0x%08X" % (key, site, caller))
                    return memo[fa]
        for addr, cons in res["data"]:
            for (cfa, _st), sites in list(cons.items()):
                for ma, back in sites:
                    ext = switch_table(cl.img, ma)
                    if ext and ext[0] == addr - back and ext[0] <= addr < ext[1]:
                        # the word is a case target of cfa's switch: drop consumers of objects that start before the table
                        cons = {key: [s for s in v if addr - s[1] >= ext[0]] for key, v in cons.items()}
                        cons = {key: v for key, v in cons.items() if v}
                        break
                else:
                    continue
                break
            live = [c for c in cons if c[1] == "LIVE" and can_run(c[0][0] if isinstance(c[0], tuple) else c[0], stack + (fa,))[0]]
            if live:
                memo[fa] = (True, "data word 0x%08X" % addr)
                return memo[fa]
        memo[fa] = (False, "no live entry")
        return memo[fa]

    bad = 0
    for site in read_sites(a.retired):
        o = closure_proof.dolxref.owner(cl.funcs, cl.starts, site)
        fa = o[0] if o else None
        if fa is None:
            print("0x%08X: no function" % site)
            bad += 1
            continue
        ok, why = can_run(fa)
        print("0x%08X in 0x%08X: %s" % (site, fa, "CAN RUN (%s)" % why if ok else "cannot run (%s)" % memo[fa][1]))
        bad += ok
    if bad:
        print("%d retired wait point(s) in functions the reference build can still run: move them to wait-points-retired-lifted.txt "
              "(lifted-only owners) or restore them" % bad)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
