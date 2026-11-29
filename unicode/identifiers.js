import data from "./properties.json" with { type: "json" };

const underscore = "_".charCodeAt(0);
export const identifierStart = [
  ...data.properties.XID_Start,
  [underscore, underscore],
].sort(([a], [b]) => a - b);
export const identifierContinue = data.properties.XID_Continue;
