"""Independent oracles for the cyclic-equivalence canonical start.

``brute_canonical`` is the trivially-correct reference used on small
sequences: enumerate every rotation and keep the first strictly smallest
one (first-index tie break).

``booth_canonical`` is an independent linear-time implementation of
Booth's minimal-rotation algorithm (failure-function based), used to
produce expected offsets for the multi-tens-of-millions element benchmark
where O(n^2) brute force is impossible.  It is cross-checked against
``brute_canonical`` on every generated short sequence.
"""

from __future__ import annotations

from typing import Sequence


def brute_canonical(seq: Sequence[int]) -> int:
    n = len(seq)
    if n == 0:
        raise ValueError("canonical start is undefined for an empty sequence")
    best = 0
    best_rot = list(seq)
    for start in range(1, n):
        rot = seq[start:] + seq[:start]
        if rot < best_rot:
            best_rot = rot
            best = start
    return best


def booth_canonical(seq: Sequence[int]) -> int:
    """Booth's algorithm returning the first smallest-rotation index."""
    n = len(seq)
    if n <= 1:
        return 0
    s = list(seq) + list(seq)
    fail = [-1] * (2 * n)
    k = 0
    for j in range(1, 2 * n):
        i = fail[j - k - 1]
        while i != -1 and s[j] != s[k + i + 1]:
            if s[j] < s[k + i + 1]:
                k = j - i - 1
            i = fail[i]
        if i == -1 and s[j] != s[k + i + 1]:
            if s[j] < s[k]:
                k = j
            fail[j - k] = -1
        else:
            fail[j - k] = i + 1
    return k % n


def canonical(seq: Sequence[int], *, force_brute_below: int = 256) -> int:
    if len(seq) <= force_brute_below:
        return brute_canonical(seq)
    return booth_canonical(seq)
