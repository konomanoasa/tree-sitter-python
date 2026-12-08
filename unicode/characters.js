import data from "./properties.json" with { type: "json" };
import { characterClass, withCharacters } from "./ranges.js";

export const identifierStart = withCharacters(data.properties.XID_Start, {
  add: "_",
});
export const identifierContinue = data.properties.XID_Continue;

export const { nfkcNameLetters } = data;

export function identifierLetter(letter, initial) {
  const forms = initial && letter === "_" ? [] : nfkcNameLetters[letter];
  return characterClass(
    [letter.codePointAt(0), ...forms].map((point) => [point, point]),
  );
}
