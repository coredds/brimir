# corner_log.py <log> [from-frame]: what the vertex tracker (VDP1 exact corners) recovers, and how much smoother the
# corners move with it, from a log of brimir_bench --vertex-tracking --corner-log <log> (56-byte records,
# VertexTracker::LogCommand)
import collections
import struct
import sys

RECORD = struct.Struct('<II16H8h')  # frame, command address, command table words, fractions
WORDS = 2
CORNERS = WORDS + 6
FRACTIONS = WORDS + 16
UNKNOWN = -0x8000
ONE = 4096.0


def sign13(value):
    return ((value & 0x1FFF) ^ 0x1000) - 0x1000


def coordinates(record):
    return 4 if (record[WORDS] & 0xF) == 6 else 8


def load(path, start):
    with open(path, 'rb') as file:
        data = file.read()
    frames = collections.OrderedDict()
    for record in RECORD.iter_unpack(data[:len(data) // RECORD.size * RECORD.size]):
        if record[0] >= start:
            frames.setdefault(record[0], []).append(record)
    return frames


def recovery(name, frames):
    total = known = commands = 0
    worst = []
    for frame, records in frames.items():
        frame_total = frame_known = 0
        for record in records:
            n = coordinates(record)
            frame_total += n
            frame_known += sum(f != UNKNOWN for f in record[FRACTIONS:FRACTIONS + n])
        total += frame_total
        known += frame_known
        commands += len(records)
        worst.append((frame_known / frame_total, frame))
    worst.sort()
    print(f'{name}: {len(frames)} frames, {commands / len(frames):.0f} commands per frame, '
          f'{100 * known / total:.2f} % of the coordinates known')
    print('  worst frames: ' + ', '.join(f'{frame} ({100 * share:.1f} %)' for share, frame in worst[:4]))


# The commands that are the only ones of a frame with their texture, colour and size
def by_look(records):
    found = {}
    for record in records:
        words = record[WORDS:FRACTIONS]
        found.setdefault((words[0], *words[2:6]), []).append(record)
    return {look: same[0] for look, same in found.items() if len(same) == 1}


# How far the same corner is from an even motion over three different pictures in a row, rounded and exact
def motion(frames):
    pictures = []
    previous = None
    for frame, records in frames.items():
        picture = [record[WORDS:CORNERS] + record[CORNERS:FRACTIONS] for record in records]
        if picture != previous:
            pictures.append((frame, by_look(records)))
        previous = picture

    rounded = []
    exact = []
    for (fa, a), (fb, b), (fc, c) in zip(pictures, pictures[1:], pictures[2:]):
        if fb - fa != fc - fb:
            continue
        for look in a.keys() & b.keys() & c.keys():
            three = (a[look], b[look], c[look])
            for i in range(coordinates(three[0])):
                if any(record[FRACTIONS + i] == UNKNOWN for record in three):
                    continue
                p = [sign13(record[CORNERS + i]) for record in three]
                e = [x + record[FRACTIONS + i] / ONE for x, record in zip(p, three)]
                speed = abs(e[2] - e[0]) / 2
                off_rounded = abs(p[0] - 2 * p[1] + p[2])
                off_exact = abs(e[0] - 2 * e[1] + e[2])
                # Slow corners on the screen only, and no scene changes
                if not 0 < speed <= 3 or max(map(abs, p)) > 600 or off_rounded > 4 or off_exact > 4:
                    continue
                rounded.append(off_rounded)
                exact.append(off_exact)

    if not rounded:
        print('  no corner that moves slowly has known fractions')
        return
    for name, values in (('rounded', rounded), ('exact', exact)):
        print(f'  {name}: off an even motion by {sum(values) / len(values):.3f} px on average, by 1 px or more in '
              f'{100 * sum(v >= 1 for v in values) / len(values):.1f} % of {len(values)} cases')


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit('usage: corner_log.py <log> [from-frame]')
    frames = load(sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 0)
    if not frames:
        sys.exit('no distorted sprites or polygons in the log')
    recovery(sys.argv[1].replace('\\', '/').split('/')[-1], frames)
    motion(frames)


main()
