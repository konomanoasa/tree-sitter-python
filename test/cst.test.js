import assert from "node:assert/strict";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { after, before, test } from "node:test";
import { buildParser, runTreeSitter } from "../scripts/tree-sitter.js";

const directory = mkdtempSync(join(tmpdir(), "python-cst-"));
const library = join(
  directory,
  process.platform === "win32" ? "python.dll" : "python.so",
);
before(() => buildParser(library));
after(() => rmSync(directory, { recursive: true, force: true }));

function parse(input, edits = [], expectedStatus = 0) {
  const result = runTreeSitter(
    ["parse", "--lib-path", library, "--lang-name", "python", ...edits],
    { input },
  );
  assert.ifError(result.error);
  assert.equal(result.status, expectedStatus, result.stderr);
  return result.stdout.split("\nstdin\t", 1)[0];
}

test("Recovery after a quoted line and a comment is stable on a fresh parse", () => {
  for (const source of [';"\n }', ";# +\n }\n", '}f"{@"x}"a'])
    assert.equal(parse(source, [], 1), parse(source, [], 1));
});

test("An unmatched closer on an indented line is rejected", () => {
  const clean = "x=1\n\ny=1";
  const damaged = "x=1\n }\ny=1";
  assert.equal(parse(damaged, [], 1), parse(damaged, [], 1));
  parse(clean, ["--edits", "4 0  }"], 1);
  assert.equal(parse(damaged, ["--edits", "4 2 "]), parse(clean));
});

test("A UTF-8 BOM and CRLF retain the byte columns of a multibyte assignment", () => {
  const tree = parse("\uFEFF値 = 1\r\n");
  assert.match(tree, /target: \(identifier \[0, 3\] - \[0, 6\]/);
  assert.match(tree, /value: \(integer \[0, 9\] - \[0, 10\]/);
});

test("NUL and undecodable UTF-8 interrupt tokens and repairs restore the normal tree", () => {
  for (const byte of [0, 0xff]) {
    for (const [before, after, replacement] of [
      ["#a", "b\nx = 1", "c"],
      ['"', '"', "x"],
      ['"\\u12', '4"', "3"],
      ['"\\N{LINE ', 'EED}"', "F"],
      ["0x", "\n", "F"],
      ["2e+", "\n", "1"],
      ["x = ", " + 1", "y"],
      ['f"}', 'x"', "}"],
      ['t"}', 'x"', "}"],
    ]) {
      const broken = Buffer.concat([
        Buffer.from(before),
        Buffer.from([byte]),
        Buffer.from(after),
      ]);
      const fresh = parse(broken, [], 1);
      assert.equal(fresh, parse(broken, [], 1));
      const restored = parse(broken, [
        "--edits",
        [Buffer.byteLength(before), 1, replacement].join(" "),
      ]);
      assert.equal(restored, parse(before + replacement + after));
    }
  }
});

test("Recovery at physical line boundaries is deterministic in separate fresh parses", () => {
  for (const input of [" *{x=1\ndef:0", "*{x=1\ndef:0", "x =\nelse: pass"]) {
    assert.equal(parse(input, [], 1), parse(input, [], 1));
  }
});
