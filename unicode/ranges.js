export function characterClass(ranges) {
  const codePointEscape = (point) => `\\u{${point.toString(16)}}`;
  const body = ranges.map(([first, last]) =>
    first === last
      ? codePointEscape(first)
      : `${codePointEscape(first)}-${codePointEscape(last)}`,
  );
  return `[${body.join("")}]`;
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
