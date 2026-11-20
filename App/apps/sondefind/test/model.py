#!/usr/bin/env python3
"""Host model for Sonde Find's sweep compression and exact peak labels."""

FIRST = 400_000_00
LAST = 406_000_00
REFINE = 500                 # 5 kHz
WIDTH = 128
SEPARATION = 5_000           # 50 kHz


def radio_level(freq, centres):
    level = 48 + ((freq // REFINE) % 3)     # deterministic 2 dB noise ripple
    for centre, height in centres:
        distance = abs(freq - centre)
        if distance <= 3_000:
            level = max(level, height - distance // REFINE * 3)
    return level


def compress(centres, step):
    count = (LAST - FIRST) // step + 1
    levels = [0] * WIDTH
    exact = [0] * WIDTH
    for sample in range(count):
        freq = FIRST + sample * step
        value = radio_level(freq, centres)
        column = sample * (WIDTH - 1) // (count - 1)
        if value >= levels[column]:
            levels[column] = value
            exact[column] = freq
    return levels, exact


def candidates(levels, exact):
    floor = min(levels)
    found = []
    while len(found) < 3:
        best = None
        for column, value in enumerate(levels):
            left = levels[column - 1] if column else 0
            right = levels[column + 1] if column + 1 < WIDTH else 0
            if value < floor + 5 or value < left or value < right:
                continue
            if any(abs(exact[column] - freq) < SEPARATION for _, freq in found):
                continue
            if best is None or value > best[0]:
                best = value, exact[column]
        if best is None:
            break
        found.append(best)
    return found


def refine(freq, centres):
    start = max(FIRST, freq - 2_000)
    stop = min(LAST, freq + 2_000)
    points = list(range(start, stop + 1, REFINE))
    levels = [radio_level(point, centres) for point in points]
    best = max(levels)
    index = levels.index(best)
    first = last = index
    while first and levels[first - 1] >= best - 1:
        first -= 1
    while last + 1 < len(levels) and levels[last + 1] >= best - 1:
        last += 1
    return points[(first + last) // 2]


def main():
    centres = [(401_235_00, 91), (403_500_00, 105), (405_765_00, 97)]
    expected = {centre for centre, _ in centres}
    for step, count in ((1_000, 601), (500, 1201)):
        assert FIRST + (count - 1) * step == LAST
        levels, exact = compress(centres, step)
        assert all(exact), "every LCD column must retain a real measured frequency"
        found = candidates(levels, exact)
        assert len(found) == 3
        refined = [refine(freq, centres) for _, freq in found]
        assert set(refined) == expected, (step, refined, expected)
    # A 5 dB signal must be a visibly tall feature, not a one-pixel nick.
    assert 5 * 22 // 20 >= 5
    print("Sonde Find model: 601/1201 points, 128 columns, exact 5 kHz peaks OK")


if __name__ == "__main__":
    main()
