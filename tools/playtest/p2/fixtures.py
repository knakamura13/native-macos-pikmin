#!/usr/bin/env python3
"""Pikmin 2 save fixtures for the play-test harness.

    python3 -I fixtures.py list [folder ...]     what is in the memory cards of these folders
    python3 -I fixtures.py make <target folder>  copies one card per story day out of the backups on this Mac

The runner looks for fixtures in $PLAYTEST_HOME/fixtures/saves/p2/<name>/. Each holds the card, its .meta file and a NOTE that
`playtest list` shows. The sources are only read. Fixtures hold a player's saves, so they never go into git.
"""
import hashlib
import pathlib
import shutil
import struct
import sys

CARD, META = "Pikmin2_SaveData", ".meta_Pikmin2_SaveData"
SOURCES = (
    "~/OpenNectar-old-saves.noindex/insurance-20261031-0007/pikmin2-oct25",
    "~/Library/Application Support/Open Nectar/save/card0-backups",
    "~/Library/Application Support/Open Nectar/save",
)
BLOCK, FIRST = 0xC000, 0x6000  # Game/MemoryCard/Mgr.h: one header, two option blocks, then four player blocks
CAVES = {
    "t_01": "Emergence Cave", "t_02": "Subterranean Complex", "t_03": "Frontier Cavern", "f_01": "Hole of Beasts",
    "f_02": "White Flower Garden", "f_03": "Bulblax Kingdom", "f_04": "Snagret Hole", "y_01": "Citadel of Spiders",
    "y_02": "Glutton's Kitchen", "y_03": "Shower Room", "y_04": "Submerged Castle", "l_01": "Cavern of Chaos",
    "l_02": "Hole of Heroes", "l_03": "Dream Den",
}


def players(card):
    """The used files of a card, from the headers that the file select screen shows."""
    data, found = pathlib.Path(card).read_bytes(), {}
    for block in range(4):
        head = data[FIRST + block * BLOCK:][:0x40]
        if len(head) < 0x40 or head[:4] not in (b"aVlP", b"PlVa"):  # 'PlVa', written by a little-endian host
            continue
        order = "<" if head[:4] == b"aVlP" else ">"
        slot = struct.unpack(order + "b", head[8:9])[0]
        names = ("saves", "day", "red", "blue", "yellow", "white", "purple", "pokos", "treasures", "cave", "floor", "minutes")
        player = dict(zip(names, struct.unpack(order + "12I", head[0x10:0x40])))
        cave = struct.pack(">I", player["cave"]).decode("ascii", "replace")
        player["cave"] = cave if cave in CAVES else None
        found[slot] = player
    return found


def describe(slot, p):
    where = "in %s floor %d" % (CAVES[p["cave"]], p["floor"] + 1) if p["cave"] else "on the area map or a stage"
    return ("file %d: day %d, %s, %d pokos, %d treasures, red %d yellow %d blue %d purple %d white %d"
            % (slot + 1, p["day"], where, p["pokos"], p["treasures"], p["red"], p["yellow"], p["blue"], p["purple"], p["white"]))


def cards(folder):
    folder = pathlib.Path(folder).expanduser()
    return sorted(path for depth in ("", "card0/", "*/", "*/card0/") for path in folder.glob(depth + CARD))


def make(target):
    target, seen, made = pathlib.Path(target), set(), 0
    for source in SOURCES:
        for card in cards(source):
            digest = hashlib.sha1(card.read_bytes()).hexdigest()
            used = players(card)
            if digest in seen or not used:
                continue
            seen.add(digest)
            slot = max(used, key=lambda s: used[s]["day"])  # the file that goto takes when no slot is named
            best = used[slot]
            folder = target / ("day%02d" % best["day"] + ("-in-%s-floor%d" % (best["cave"].replace("_", ""), best["floor"] + 1) if best["cave"] else ""))
            if folder.exists():
                continue
            folder.mkdir(parents=True)
            shutil.copyfile(card, folder / CARD)
            if (card.parent / META).exists():
                shutil.copyfile(card.parent / META, folder / META)
            (folder / "NOTE").write_text(describe(slot, best) + "\n")
            made += 1
    print("%d fixtures made in %s" % (made, target))


def main():
    if len(sys.argv) >= 3 and sys.argv[1] == "make":
        make(sys.argv[2])
    elif len(sys.argv) >= 2 and sys.argv[1] == "list":
        for folder in sys.argv[2:] or SOURCES:
            for card in cards(folder):
                print(card.parent.parent.name if card.parent.name == "card0" else card.parent.name)
                for slot, player in sorted(players(card).items()):
                    print("    " + describe(slot, player))
    else:
        print(__doc__)
        return 2
    return 0


sys.exit(main())
