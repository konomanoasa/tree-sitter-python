import { readFileSync, writeFileSync } from "node:fs";
import { mergeRanges } from "../unicode/ranges.js";

const output = new URL("../unicode/properties.json", import.meta.url);
const version = "17.0.0";
const sources = [
  `https://www.unicode.org/Public/${version}/ucd/DerivedCoreProperties.txt`,
  `https://www.unicode.org/Public/${version}/ucd/UnicodeData.txt`,
];
const names = [
  "False",
  "None",
  "True",
  "__debug__",
  "__future__",
  "barry_as_FLUFL",
  "a",
  "r",
  "s",
];

async function readUcd(source, version) {
  const response = await fetch(source, { signal: AbortSignal.timeout(30_000) });
  if (!response.ok) throw new Error(`${source} returned ${response.status}`);
  const text = await response.text();
  const name = source.split("/").at(-1).slice(0, -4);
  if (name === "UnicodeData") {
    const rows = text.trimEnd().split("\n");
    if (
      !rows[0].startsWith("0000;<control>;") ||
      !rows.at(-1)?.startsWith("10FFFD;<Plane 16 Private Use, Last>;") ||
      rows.some((row) => row.split(";").length !== 15)
    )
      throw new Error(`Invalid or incomplete UCD data from ${source}`);
    return text;
  }
  const header = `# ${name}-${version}.txt`;
  if (!text.startsWith(header) || !/#\s*EOF$/.test(text.trimEnd()))
    throw new Error(`Invalid or incomplete UCD data from ${source}`);
  return text;
}

function propertyRanges(text, property) {
  const pattern = /^([0-9A-F]+)(?:\.\.([0-9A-F]+))?[ \t]*;[ \t]*([^#\r\n]+)/gm;
  const ranges = [];
  for (const [, lo, hi = lo, name] of text.matchAll(pattern)) {
    if (property.test(name.trim()))
      ranges.push([Number.parseInt(lo, 16), Number.parseInt(hi, 16)]);
  }
  if (!ranges.length) throw new Error(`Missing UCD property ${property}`);
  return mergeRanges(ranges);
}

function nameLetters(text, continuation) {
  const decompositions = new Map();
  for (const line of text.trimEnd().split("\n")) {
    const [value, , , , , mapping] = line.split(";");
    if (!mapping) continue;
    const points = mapping
      .replace(/^<\w+> /, "")
      .split(" ")
      .map((part) => Number.parseInt(part, 16));
    decompositions.set(Number.parseInt(value, 16), points);
  }

  function expand(code) {
    const parts = decompositions.get(code);
    return parts ? parts.map(expand).join("") : String.fromCodePoint(code);
  }

  const forms = new Map();
  for (const code of decompositions.keys()) {
    const spelling = expand(code);
    if (!names.some((name) => name.includes(spelling))) continue;
    if (!continuation.some(([lo, hi]) => lo <= code && code <= hi)) continue;
    if (!forms.has(spelling)) forms.set(spelling, []);
    forms.get(spelling).push(code);
  }
  return Object.fromEntries(
    [...forms.keys()].sort().map((key) => [key, forms.get(key)]),
  );
}

const check = process.argv[2] === "--check";
if (process.argv.length !== (check ? 3 : 2))
  throw new Error("Usage: node scripts/generate-unicode.js [--check]");

const [core, unicodeData] = await Promise.all(
  sources.map((source) => readUcd(source, version)),
);
const properties = {
  XID_Continue: propertyRanges(core, /^XID_Continue$/),
  XID_Start: propertyRanges(core, /^XID_Start$/),
};
const nfkcNameLetters = nameLetters(unicodeData, properties.XID_Continue);
const data = { version, sources, properties, nfkcNameLetters };
const json = JSON.stringify(data, null, 2).replace(
  /\[\n +([0-9]+(?:,\n +[0-9]+)*)\n +\]/g,
  (_, row) => `[${row.replaceAll(/,\n +/g, ", ")}]`,
);
const generated = `${json}\n`;
if (check) {
  if (readFileSync(output, "utf8") !== generated)
    throw new Error(
      "unicode/properties.json is stale. Run npm run generate:unicode.",
    );
} else writeFileSync(output, generated);
