export function characterClass(ranges) {
  const codePointEscape = (point) => `\\u{${point.toString(16)}}`;
  const body = ranges.map(([first, last]) =>
    first === last
      ? codePointEscape(first)
      : `${codePointEscape(first)}-${codePointEscape(last)}`,
  );
  return `[${body.join("")}]`;
}
