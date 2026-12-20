import data from "./properties.json" with { type: "json" };
import { withCharacters } from "./ranges.js";

export const identifierStart = withCharacters(data.properties.XID_Start, {
  add: "_",
});
export const identifierContinue = data.properties.XID_Continue;

export const { nfkcNameLetters } = data;
