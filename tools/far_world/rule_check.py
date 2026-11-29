"""Far World W-B rule check: compares a Far World ON trace with the original (OFF) trace of the same tape.

Frames below are layout-pass indices (the n-th pass of the run). Both traces are written by the runtime when SHADOW_FAR_WORLD_TRACE names a file (far_world/entity_range.cpp):
JSON lines with "e" = stage | eye | spawn | orig | reg | start | group | leave | holder | held_id_lookup.

  rule_check.py <off-trace.jsonl> <on-trace.jsonl> [--report out.json]

Checks (exit 1 if any fails):
  R1  no gated event of a far life before its orig_seen: every registry registration, lock-on / damage start and
      death / group notification of a slot during a life that began beyond the original range comes at or after
      that life's orig frame (the runtime counts the same as "gated events before orig_seen");
  R2  while the camera path of the two runs is still identical (eye equal to 1e-3 in every frame), every moment an
      entity's gameplay starts in the ON run (orig frame of a far life, spawn frame of a near life) is a frame in
      which the original spawned that same layout entry, and every original spawn of an entry the ON run already
      held alive by the far range is matched by that life's orig frame;
  R3  no registry lookup of the held id;
and reports the first frame where the camera paths differ (the runs diverge: what follows is no longer comparable
frame for frame) and the counts.
"""
from __future__ import annotations

import argparse
import json
import sys
from collections import defaultdict


def load(path):
    """The events, each with "n": the index of the layout pass it belongs to (the game's frame counter "f" is
    restored at a checkpoint restart, so it is not monotonic; the pass index is)."""
    events = []
    n = -1
    with open(path, encoding="utf-8") as stream:
        for line in stream:
            line = line.strip()
            if not line:
                continue
            e = json.loads(line)
            if e["e"] == "eye":
                n += 1
            e["gf"] = e.get("f")
            e["f"] = n
            events.append(e)
    return events


def eyes(events):
    return {e["f"]: e["p"] for e in events if e["e"] == "eye"}


def divergence(off_eyes, on_eyes):
    common = sorted(set(off_eyes) & set(on_eyes))
    for f in common:
        a, b = off_eyes[f], on_eyes[f]
        if any(abs(x - y) > 1e-3 for x, y in zip(a, b)):
            return f
    return (common[-1] + 1) if common else 0


def lives(events):
    """Per slot, the ON lives: [(spawn_f, far, orig_f or None, life)] in order."""
    per = defaultdict(list)
    for e in events:
        if e["e"] == "spawn":
            per[e["slot"]].append({"spawn": e["f"], "far": e.get("far", 0), "orig": None if e.get("far", 0) else e["f"],
                                   "life": e["life"], "cls": e.get("cls", "")})
        elif e["e"] == "orig":
            for life in reversed(per[e["slot"]]):
                if life["life"] == e["life"]:
                    life["orig"] = e["f"]
                    break
    return per


def life_at(per_slot, frame):
    current = None
    for life in per_slot:
        if life["spawn"] <= frame:
            current = life
    return current


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("off")
    ap.add_argument("on")
    ap.add_argument("--report")
    a = ap.parse_args()
    off, on = load(a.off), load(a.on)
    div = divergence(eyes(off), eyes(on))
    on_lives = lives(on)

    # R1: gated events during far lives come at or after orig.
    r1_bad = []
    r1_checked = 0
    for e in on:
        if e["e"] not in ("reg", "start", "group") or e.get("slot", -1) < 0:
            continue
        life = life_at(on_lives.get(e["slot"], []), e["f"])
        if life is None or not life["far"]:
            continue
        r1_checked += 1
        if life["orig"] is None or e["f"] < life["orig"]:
            r1_bad.append(e)

    # R2: gameplay starts vs the original's spawns, before the divergence.
    off_spawns = defaultdict(set)
    for e in off:
        if e["e"] == "spawn":
            off_spawns[e["slot"]].add(e["f"])
    starts_checked = starts_matched = 0
    unmatched = []
    for slot, ls in on_lives.items():
        for life in ls:
            start = life["orig"]
            if start is None or start >= div:
                continue
            starts_checked += 1
            if start in off_spawns.get(slot, ()):
                starts_matched += 1
            else:
                unmatched.append({"slot": slot, "cls": life["cls"], "start": start, "far": life["far"],
                                  "off_spawns": sorted(f for f in off_spawns.get(slot, ()) if abs(f - start) < 600)})
    # Original spawns of an entry the ON run held alive from the far range: the first one inside that life must be
    # the life's orig frame.
    held_checked = held_matched = 0
    held_bad = []
    for slot, frames in off_spawns.items():
        for f in sorted(frames):
            if f >= div:
                continue
            life = life_at(on_lives.get(slot, []), f)
            if life is None or not life["far"] or life["spawn"] == f:
                continue
            held_checked += 1
            if life["orig"] is not None and life["orig"] <= f:
                held_matched += 1
            else:
                held_bad.append({"slot": slot, "cls": life["cls"], "off_spawn": f, "on_spawn": life["spawn"],
                                 "on_orig": life["orig"]})

    held_lookups = sum(1 for e in on if e["e"] == "held_id_lookup")
    far_lives = sum(1 for ls in on_lives.values() for l in ls if l["far"])
    far_by_class = defaultdict(int)
    for ls in on_lives.values():
        for l in ls:
            if l["far"]:
                far_by_class[l["cls"]] += 1
    report = {
        "divergence_pass": div,
        "divergence_game_frame": next((e["gf"] for e in on if e["e"] == "eye" and e["f"] == div), None),
        "off_passes": max(eyes(off)) if eyes(off) else None,
        "on_passes": max(eyes(on)) if eyes(on) else None,
        "far_lives": far_lives,
        "far_lives_by_class": dict(sorted(far_by_class.items())),
        "R1_gated_events_checked": r1_checked,
        "R1_gated_events_before_orig": len(r1_bad),
        "R1_examples": r1_bad[:10],
        "R2_gameplay_starts_before_divergence": starts_checked,
        "R2_matched_original_spawn_frame": starts_matched,
        "R2_unmatched": unmatched[:20],
        "R2_original_spawns_inside_far_lives": held_checked,
        "R2_original_spawns_matched_by_orig": held_matched,
        "R2_held_unmatched": held_bad[:20],
        "R3_held_id_lookups": held_lookups,
    }
    ok = not r1_bad and starts_checked == starts_matched and held_checked == held_matched and held_lookups == 0
    report["pass"] = ok
    text = json.dumps(report, indent=1)
    print(text)
    if a.report:
        with open(a.report, "w", encoding="utf-8") as out:
            out.write(text)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
