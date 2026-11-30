#!/usr/bin/env python3
"""Generate docs/distance-streaming/stageload/INVENTORY.md from the RE record's 06-stage-load-flow/functions.tsv.

usage: gen_inventory.py <06-stage-load-flow/functions.tsv> <out INVENTORY.md>
The status of each function is decided here; OWNED must equal stageload::guest::owned_functions().
"""
import sys

OWNED = {
    0x80176FE8: 'stage_table.h index_of; guest_owners StageTable::indexOf',
    0x80177020: 'stage_table.h find; guest_owners find_row (typed table)',
    0x80176FC8: 'stage_table.h mission; guest_owners mission_of',
    0x800B789C: 'guest_owners record_singleton',
    0x80203BC4: 'stage_table.h stage_record; guest_owners record_set',
    0x80203C80: 'guest_owners record_flag20',
    0x80178A2C: 'guest_owners mode_singleton',
    0x801780C8: 'guest_owners StageManager::current',
    0x800CA7F0: 'setid.h setid_bit / SetIdTable; guest_owners mark_used_types',
    0x8001299C: 'guest_owners resource_add',
    0x800128D8: 'guest_owners resource_add_dynamic',
    0x800127F8: 'guest_owners resource_remove',
    0x80012A30: 'guest_owners resource_update',
    0x800122A0: 'guest_owners resource_task_exec',
    0x80177684: 'guest_owners init_ctor',
    0x80177510: 'guest_owners init_update',
    0x801773CC: 'guest_owners init_blocks_ready',
    0x801783D4: 'guest_owners build',
    0x801781B8: 'guest_owners teardown',
    0x80178A48: 'guest_owners stage_update',
    0x8017837C: 'guest_owners retry_dat',
    0x80177868: 'guest_owners dat_request',
    0x802062AC: 'guest_owners restart_update',
    0x802046BC: 'guest_owners continue_update',
    0x80178C2C: 'guest_owners manager_ctor',
    0x80178B2C: 'guest_owners StageManager::setTeardown',
    0x80178B38: 'guest_owners request_end',
}

NOT_INSTALLED = {0x800CA7F0: 'the setobj piece may own it', 0x80176FE8: 'hot leaf', 0x80177020: 'hot leaf',
                 0x80176FC8: 'hot leaf', 0x80203C80: 'hot leaf', 0x800B789C: 'hot leaf', 0x80178A2C: 'hot leaf',
                 0x801780C8: 'hot leaf', 0x80178B2C: 'hot leaf'}

YIELD = ('reads a file synchronously (whole-file reader 0x800450C4 / ONE sync open); the read itself is the asyncio seam. '
         'Its callers (the build, the resource pass) are installed as resumable owners and call it as the original does')
RULES = [
    ({0x80206868, 0x80206818, 0x801D66E0, 0x801D64FC, 0x801F2A80, 0x801F2CE4, 0x801F2A2C, 0x801D8A20, 0x801D8AFC,
      0x801D89A0, 0x8004ABF8, 0x8004A894, 0x8004A6AC, 0x801CEC6C, 0x801C873C, 0x801C85AC, 0x801C8340, 0x801C8444,
      0x80048738, 0x8004867C, 0x80047F5C, 0x80048574, 0x800CB044, 0x800C0794, 0x800C0870, 0x800C07F4, 0x800C0770,
      0x80209288, 0x80177798, 0x80177760, 0x80177B30, 0x80177848, 0x801777F0},
     'NOT DONE', 'loose-file loader / release of the build: ' + YIELD + '; its allocation order is guest-visible '
                 '(heap layout E1/E2), so it stays the game\'s code. Host side: the manifest + prefetch cache serve its bytes'),
    ({0x80014C58, 0x800149F4, 0x8006B3CC, 0x8006B1B8, 0x8006B59C, 0x8006B634, 0x800122D4, 0x800123B8},
     'NOT DONE', 'resource object / singleton: the archive load is the archives piece (ONE layer, member parse 0x80013C30); '
                 'called by the proven ResourceManager owners through its vtable (seam)'),
    ({0x8015DC38, 0x8015DC04, 0x80169248, 0x8016914C, 0x8005E3C8, 0x8005E394, 0x801C0998, 0x801C096C, 0x801A238C,
      0x801A2364, 0x80196EB8, 0x801A2420, 0x80289C0C, 0x8027B1B4, 0x8027B160, 0x8027B120, 0x8027B0E0, 0x800AD790,
      0x800AD680, 0x801D3188, 0x801D30B4, 0x801D310C, 0x803054B8, 0x801D2498, 0x801D1A1C, 0x801D1F50},
     'NOT DONE', 'archive producer (stageLoad / stageRelease, character / effect slots): queues ResourceOneFile objects '
                 'under the proven key functions; belongs to the object types (setobj piece) and the archives piece'),
    ({0x8016AE14, 0x8016ADC4, 0x80287184, 0x80287140, 0x80287284, 0x80287240, 0x802871FC, 0x802871B8},
     'NOT DONE', 'stage-table hook (per-stage tasks): called by the proven build / teardown / restart / continue owners '
                 'with r3 = the row; the hooks create gameplay tasks'),
    ({0x80173CEC, 0x80171BA0, 0x80171C28, 0x80171AC4, 0x801719AC, 0x8017175C, 0x801713DC},
     'NOT DONE', 'in-stage event scenes: outside the assigned scope (build / teardown / init / restart / continue); async '
                 'archive through TBGRead + member parse (archives / asyncio seams); RwMalloc retry bug in README'),
    ({0x802D11CC, 0x802D1900, 0x802D21B4, 0x802D20F8, 0x802D0040, 0x802D06CC, 0x802D0DF0},
     'NOT DONE', 'sequence-manager phase (call site of the StageManager ctor): the stage flow begins at the proven ctor'),
    ({0x80045320}, 'NOT DONE', 'TBGRead pause setter: asyncio piece (called by the proven ctor / init task)'),
    ({0x80049BB8, 0x80049B3C, 0x80049B1C}, 'NOT DONE', 'allocator wrappers (memory work): the hint is ignored'),
    ({0x800450C4}, 'NOT DONE', 'whole-file reader: asyncio piece (area 08)'),
    ({0x800CBC54, 0x800CA780, 0x800CA720}, 'NOT DONE', 'set data (area 01, setobj piece): called by the proven build'),
    ({0x8016AD3C}, 'NOT DONE', 'TFogSet ctor (fog piece): called by the proven build'),
    ({0x80013C30}, 'NOT DONE', 'ResourceOneFile member parse (archives piece)'),
    ({0x80177964}, 'NOT DONE', 'dat.one callback (TBlockManage create + texCM sync read: landstream seam; ' + YIELD + ')'),
    ({0x8017813C}, 'NOT DONE', 'StageManager state 2: runs the stage-action controller (gameplay actions, not loading)'),
    ({0x80178B90}, 'NOT DONE', 'StageManager dtor (phase object, holder release): not on the load path'),
    ({0x80177704}, 'NOT DONE', 'TStageInitalizeTask dtor: Task base dtor only'),
    ({0x80177268, 0x801771EC, 0x80179008, 0x8007993C, 0x80177EE0, 0x80177EA0, 0x80177E60, 0x801788C4, 0x80178834,
      0x80178874, 0x80178358, 0x80203BA0},
     'NOT DONE', 'helper / holder / start-data function called by the proven owners (players, holders, start data); no '
                 'load-flow decision inside'),
    ({0x80345228, 0x803451D4, 0x801747A0, 0x8034C25C, 0x801D0CE0, 0x801DA140, 0x800C9518, 0x801D2204, 0x801E79AC,
      0x80058B2C, 0x80297B30, 0x8016E4EC, 0x801D3D20, 0x801D3EA8, 0x801D5218, 0x8005328C},
     'NOT DONE', 'subsystem constructor / init the build only calls (task-tree order and allocation sizes are fixed by the '
                 'proven build; the bodies belong to their subsystems)'),
]


def main(argv):
    rows = []
    with open(argv[1], encoding='utf-8') as f:
        header = f.readline().rstrip('\n').split('\t')
        for line in f:
            rows.append(dict(zip(header, line.rstrip('\n').split('\t'))))
    seen = set()
    body = []
    counts = {}
    for c in rows:
        a = int(c['address'], 16)
        seen.add(a)
        if a in OWNED:
            st, why = 'PROVEN', OWNED[a] + ('; INSTALLED' if a not in NOT_INSTALLED else '; not installed (%s)' % NOT_INSTALLED[a])
        else:
            st, why = 'NOT DONE', 'UNCLASSIFIED'
            for addrs, s, w in RULES:
                if a in addrs:
                    st, why = s, w
                    break
        counts[st] = counts.get(st, 0) + 1
        body.append('| 0x%08X | %s | %s | %s |' % (a, c['name'].replace('|', '/'), st, why))
    extra = sorted(set(OWNED) - seen)
    for a in extra:
        counts['PROVEN'] = counts.get('PROVEN', 0) + 1
        body.append('| 0x%08X | (not a row of the RE inventory) | PROVEN | %s |' % (a, OWNED[a]))
    out = ['# stageload: function inventory', '',
           'Every guest function of RE area 06 (`distance-streaming-re/06-stage-load-flow/functions.tsv`, %d rows) and its '
           'native state. Generated by `tools/stageload/gen_inventory.py` (its owner list equals '
           '`stageload::guest::owned_functions()`).' % len(rows), '',
           'Counts: ' + ', '.join('%s %d' % kv for kv in sorted(counts.items())) + '.', '',
           'Installed in the game (default ON, SHADOW_NATIVE_STAGELOAD): every PROVEN row marked INSTALLED (gate 12/12, A/B '
           'inside the spread; README section 4). '
           'Status: **PROVEN** = native owner compared against the original instructions by `stageload_oracle_tests` '
           '(domain and controls in its header and in README.md); **REPLACED-BY-DESIGN** = the role is taken by a native '
           'module; **NOT DONE** = still the game\'s code, with the reason.', '',
           '| Address | Name (RE) | Status | Native / reason |', '|---|---|---|---|'] + body
    with open(argv[2], 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(out) + '\n')
    print(counts)


if __name__ == '__main__':
    main(sys.argv)
