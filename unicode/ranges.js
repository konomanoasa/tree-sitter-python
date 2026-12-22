export function mergeRanges(ranges) {
  const merged = [];
  for (const [lo, hi] of ranges.toSorted(([a], [b]) => a - b)) {
    const last = merged.at(-1);
    if (last && lo <= last[1] + 1) last[1] = Math.max(last[1], hi);
    else merged.push([lo, hi]);
  }
  return merged;
}

export function withCharacters(ranges, { add }) {
  const result = [...ranges];
  for (const character of add) {
    const point = character.codePointAt(0);
    if (!result.some(([first, last]) => first <= point && point <= last)) {
      result.push([point, point]);
    }
  }
  return result.sort(([a], [b]) => a - b);
}

export function rangeRows(ranges) {
  return ranges.map(
    ([lo, hi]) => `    {0x${lo.toString(16)}, 0x${hi.toString(16)}},`,
  );
}
