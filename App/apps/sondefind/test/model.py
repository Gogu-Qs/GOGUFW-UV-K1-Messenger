#!/usr/bin/env python3
"""Host model for the fixed Sonde Find sweep and six exact peak labels."""

FIRST = 40_000_000
LAST = 40_600_000
STEP = 500                   # 5 kHz
WIDTH = 128
SEPARATION = 5_000           # 50 kHz
PEAK_MARGIN = 6
PEAK_CONTRAST = 3


def radio_level(freq, centres):
    level = 48 + ((freq // STEP) % 3)
    for centre, height in centres:
        distance = abs(freq - centre)
        if distance <= 3_000:
            level = max(level, height - distance // STEP * 3)
    return level


def compress(centres, spike=None, flat=None):
    count = (LAST - FIRST) // STEP + 1
    levels = [0] * WIDTH
    first_sample = [0] * WIDTH
    last_sample = [0] * WIDTH
    previous = -1
    for sample in range(count):
        freq = FIRST + sample * STEP
        second = radio_level(freq, centres)
        if flat and abs(freq - flat[0]) <= flat[1]:
            second = max(second, flat[2])
        first = 255 if freq == spike else second
        value = min(first, second)
        column = sample * (WIDTH - 1) // (count - 1)
        if column != previous or value > levels[column]:
            levels[column] = value
            first_sample[column] = last_sample[column] = sample
        elif value == levels[column]:
            last_sample[column] = sample
        previous = column
    return levels, first_sample, last_sample


def candidate_centre(levels, first, last, x):
    value = levels[x]
    left = right = x
    while left and levels[left - 1] + 1 >= value:
        left -= 1
        if levels[left] >= value:
            return None
    while right + 1 < WIDTH and levels[right + 1] + 1 >= value:
        right += 1
        if levels[right] > value:
            return None
    if right - left + 1 > 6:
        return None
    lower = levels[left - 2] if left >= 2 else 0
    upper = levels[right + 2] if right + 2 < WIDTH else 0
    if value < max(lower, upper) + PEAK_CONTRAST:
        return None
    return FIRST + (first[left] + last[right]) // 2 * STEP


def candidates(levels, first, last):
    floor = sorted(levels)[WIDTH // 2]
    eligible = []
    for x, value in enumerate(levels):
        if value >= floor + PEAK_MARGIN:
            centre = candidate_centre(levels, first, last, x)
            if centre is not None:
                eligible.append((value, centre))
    found = []
    for value, centre in sorted(eligible, key=lambda peak: -peak[0]):
        if all(abs(centre - freq) >= SEPARATION for _, freq in found):
            found.append((value, centre))
            if len(found) == 6:
                break
    return found


def main():
    assert len(range(FIRST, LAST + 1, STEP)) == 1201
    centres = [
        (40_000_000, 91), (40_123_500, 109), (40_216_500, 85),
        (40_350_000, 105), (40_428_500, 93), (40_576_500, 97),
        (40_600_000, 90),
    ]
    scan = compress(centres)
    assert all(scan[1][1:]), "every interior LCD column must retain a measured sample"
    expected = sorted(((level, freq) for freq, level in centres), reverse=True)[:6]
    assert candidates(*scan) == expected
    assert candidates(*compress([], spike=40_350_000)) == []
    assert candidates([48] * 32 + [95] * 64 + [48] * 32, scan[1], scan[2]) == []
    assert candidates(*compress([(40_100_000, 90), (40_103_500, 86)])) == [
        (90, 40_100_000)
    ]
    assert candidates(*compress([], flat=(40_453_000, 6000, 110))) == [(110, 40_453_000)]
    assert candidates(*compress([(40_502_500, 56)])) == [(56, 40_502_500)]
    assert candidates(*compress([(40_502_500, 55)])) == []
    print("Sonde Find model: 1,201 points, six ranked frequencies, band edges, 404.530 MHz flat-top carrier and interference rejection OK")


if __name__ == "__main__":
    main()
