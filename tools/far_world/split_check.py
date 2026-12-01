"""Far World enemy split check: compares a Far World ON trace with the original (OFF) trace of the same tape.

Both traces come from SHADOW_FAR_WORLD_TRACE (far_world/entity_range.cpp); the OFF one from the read-only observers.
Pass index "n" = the n-th layout pass of the run (the game's frame counter restarts at a checkpoint; the pass index
does not). docs/far-world/ENEMY_SPLIT.md "Measurement".

  split_check.py <off-trace.jsonl> <on-trace.jsonl> [--report out.json]

Reported (exit 1 if a rule fails):
  rule E1  no far life of an enemy-coupled class in the ON run (enemies have no far life);
  rule E2  while the camera paths are identical, the ON run spawns the enemy-coupled entries in exactly the passes
           and the order the original does;
  rule E3  no ON enemy life spans an original despawn (an original respawn inside an ON life, before the paths
           diverge): the step-11 leak, enemies kept alive and active beyond the original leave radius;
  and, for the comparison: the first pass where the camera paths differ, the first pass where the global random
  generator's digest differs, the enemy registry sequence (registrations by slot, removals by id) and the death /
  group notifications compared up to the camera divergence, and the far lives by class.
Older traces (step 11) carry no "mt" digest and no "unreg" events: those parts are reported as unavailable.
"""
from __future__ import annotations

import argparse
import json
import sys
from collections import Counter, defaultdict

# docs/far-world/ENEMY_SPLIT.md, category (c) (entity_range.cpp kClasses).
ENEMY_COUPLED = {
    "GUN_SOLDIER", "GUN_BEETLE", "GUN_BIGFOOT", "GUN_ROBOT", "BK_GIANT", "BK_SOLDIER", "BK_WINGLARGE", "BK_WINGSMALL",
    "BK_WORM", "BK_LARVA", "BK_CHAOS", "BK_NINJA", "EGG_PAWN", "EGG_PIERROT", "EGG_SHADOWANDROID", "BLACK_BULL_0210",
    "BLACK_BULL_0412", "HEAVY_DOG_0410", "HEAVY_DOG_0510", "BLACK_DOOM", "EGG_MECA_0310", "EGG_MECA_0411",
    "EGG_MECA_0511", "Diablon", "EGG_LASTMECH", "DEVIL_DOOM", "SET GENERATOR", "EggFleet", "BA GUNSHIP", "ARKCANNON",
    "DEFENSE_SYSTEM", "TANK", "Helicopter", "BK_TANK_COLI", "SET_VEHICLE", "SET_CHARACTOR", "WATCH CAMERA", "Monster",
    "MonsterControl", "SETCOLLISION", "DOOR", "BASE DOOR", "MORPHDOOR",
}


def load(path):
    events, n = [], -1
    with open(path, encoding="utf-8") as stream:
        for line in stream:
            line = line.strip()
            if not line:
                continue
            e = json.loads(line)
            if e["e"] == "eye":
                n += 1
            e["n"] = n
            events.append(e)
    return events


def first_difference(a, b, key):
    """First pass n present in both where key(a[n]) != key(b[n]); the end of the shorter run if none."""
    common = sorted(set(a) & set(b))
    for n in common:
        if key(a[n]) != key(b[n]):
            return n
    return (common[-1] + 1) if common else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("off")
    ap.add_argument("on")
    ap.add_argument("--report")
    args = ap.parse_args()
    off, on = load(args.off), load(args.on)
    eye_off = {e["n"]: e for e in off if e["e"] == "eye"}
    eye_on = {e["n"]: e for e in on if e["e"] == "eye"}
    div = first_difference(eye_off, eye_on, lambda e: [round(x, 3) for x in e["p"]])
    has_mt = any("mt" in e for e in eye_off.values()) and any("mt" in e for e in eye_on.values())
    mt_div = first_difference(eye_off, eye_on, lambda e: e.get("mt")) if has_mt else None

    cls_of = {}
    for e in off + on:
        if e["e"] == "spawn":
            cls_of[e["slot"]] = e["cls"]

    # E1: far lives of enemy-coupled classes.
    far_by_class = Counter(e["cls"] for e in on if e["e"] == "spawn" and e.get("far", 0))
    e1_bad = {c: k for c, k in far_by_class.items() if c in ENEMY_COUPLED}

    # E2: enemy-coupled spawns before the divergence, pass for pass, in order.
    def enemy_spawns(events, limit):
        return [(e["n"], e["slot"], e["cls"]) for e in events
                if e["e"] == "spawn" and e["cls"] in ENEMY_COUPLED and e["n"] < limit]
    s_off, s_on = enemy_spawns(off, div), enemy_spawns(on, div)
    e2_first = next((i for i, (a, b) in enumerate(zip(s_off, s_on)) if a != b), None)
    e2_ok = s_off == s_on
    whole_off = Counter(e["cls"] for e in off if e["e"] == "spawn" and e["cls"] in ENEMY_COUPLED)
    whole_on = Counter(e["cls"] for e in on if e["e"] == "spawn" and e["cls"] in ENEMY_COUPLED)

    # E3: ON enemy lives spanning an original despawn (before the divergence).
    off_spawn_passes = defaultdict(list)
    for e in off:
        if e["e"] == "spawn":
            off_spawn_passes[e["slot"]].append(e["n"])
    lives = defaultdict(list)
    for e in on:
        if e["e"] == "spawn":
            lives[e["slot"]].append({"start": e["n"] if not e.get("far", 0) else None, "far": e.get("far", 0),
                                     "spawn": e["n"], "end": None})
        elif e["e"] == "orig" and lives[e["slot"]]:
            lives[e["slot"]][-1]["start"] = e["n"]
        elif e["e"] == "leave" and lives[e["slot"]]:
            lives[e["slot"]][-1]["end"] = e["n"]
    for slot, ls in lives.items():  # a life ends at the next spawn of its slot at the latest
        for a, b in zip(ls, ls[1:]):
            if a["end"] is None:
                a["end"] = b["spawn"]
    def spanning(limit):
        found = []
        for slot, ls in lives.items():
            # Only classes the ON run lets leave by the far range (a class with far lives): every other class leaves
            # by the original test, which the trace does not log.
            if cls_of.get(slot) not in ENEMY_COUPLED or cls_of.get(slot) not in far_by_class:
                continue
            for life in ls:
                if life["start"] is None:
                    continue
                end = life["end"] if life["end"] is not None else 10 ** 9
                inside = [n for n in off_spawn_passes.get(slot, []) if life["start"] < n < min(end, limit)]
                if inside:
                    found.append({"slot": slot, "cls": cls_of[slot], "on_start": life["start"],
                                  "on_spawn": life["spawn"], "far": life["far"], "original_respawns_inside": inside})
        return found
    e3_bad = spanning(div)
    # Informational: the same over the whole run (after the divergence the routes differ, so this is approximate).
    e3_whole = spanning(10 ** 9)

    # Registry and notifications up to the divergence.
    def seq(events, kinds, fields, limit):
        return [tuple([e["e"]] + [e.get(f) for f in fields]) for e in events if e["e"] in kinds and e["n"] < limit]
    reg_off = seq(off, ("reg", "unreg"), ("slot", "id"), div)
    reg_on = seq(on, ("reg", "unreg"), ("slot", "id"), div)
    grp_off = seq(off, ("group",), ("n", "slot", "kind"), div)
    grp_on = seq(on, ("group",), ("n", "slot", "kind"), div)
    has_reg = any(e["e"] == "unreg" for e in off + on) or any(e["e"] == "reg" and "held" not in e for e in off)

    report = {
        "passes": {"off": max(eye_off) + 1 if eye_off else 0, "on": max(eye_on) + 1 if eye_on else 0},
        "camera_identical_until_pass": div,
        "camera_divergence_game_frame": eye_on.get(div, {}).get("f"),
        "random_digest_identical_until_pass": mt_div,
        "far_lives_by_class": dict(sorted(far_by_class.items())),
        "E1_far_enemy_lives": e1_bad,
        "E2_enemy_spawns_before_divergence": {"off": len(s_off), "on": len(s_on), "equal": e2_ok,
                                               "first_difference_index": e2_first},
        "enemy_spawns_whole_run": {"off": dict(sorted(whole_off.items())), "on": dict(sorted(whole_on.items()))},
        "E3_enemy_lives_across_an_original_despawn": e3_bad[:20],
        "E3_count": len(e3_bad),
        "E3_whole_run_approximate": {"count": len(e3_whole), "lives": e3_whole[:20]},
        "registry_before_divergence": ({"off": len(reg_off), "on": len(reg_on), "equal": reg_off == reg_on}
                                       if has_reg else "unavailable (trace without registry observers)"),
        "group_notifications_before_divergence": {"off": len(grp_off), "on": len(grp_on), "equal": grp_off == grp_on},
    }
    ok = not e1_bad and e2_ok and not e3_bad
    report["pass"] = ok
    text = json.dumps(report, indent=1)
    print(text)
    if args.report:
        with open(args.report, "w", encoding="utf-8") as out:
            out.write(text)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
