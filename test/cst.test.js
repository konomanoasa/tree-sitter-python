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

function parse(input) {
  const result = runTreeSitter(
    ["parse", "--lib-path", library, "--lang-name", "python"],
    { input },
  );
  assert.ifError(result.error);
  assert.equal(result.status, 0, result.stderr);
  return result.stdout;
}

test("A UTF-8 BOM and CRLF retain the byte columns of a multibyte assignment", () => {
  const tree = parse("\uFEFF値 = 1\r\n");
  assert.match(tree, /target: \(identifier \[0, 3\] - \[0, 6\]/);
  assert.match(tree, /value: \(integer \[0, 9\] - \[0, 10\]/);
});

test("A comment keeps its text on both sides of an invalid UTF-8 run", () => {
  const tree = parse(Buffer.from([35, 65, 255, 254, 66, 10, 120, 61, 49]));
  assert.match(tree, /comment_content \[0, 1\] - \[0, 2\]/);
  assert.match(tree, /invalid_encoding \[0, 2\] - \[0, 4\]/);
  assert.match(tree, /comment_content \[0, 4\] - \[0, 5\]/);
  assert.match(tree, /assignment \[1, 0\] - \[1, 3\]/);
});

test("NUL at the start of an assignment value preserves the subsequent operand", () => {
  const tree = parse("x = \u0000y");
  assert.match(tree, /invalid_character \[0, 4\] - \[0, 5\]/);
  assert.match(tree, /value: \(identifier \[0, 5\] - \[0, 6\]/);
});

test("An undecodable byte interrupts a Unicode escape without duplicating the cause", () => {
  const source = Buffer.concat([
    Buffer.from('"\\u12'),
    Buffer.from([255]),
    Buffer.from('x"'),
  ]);
  const tree = parse(source);
  assert.match(tree, /escape_sequence \[0, 1\] - \[0, 5\]/);
  assert.match(tree, /invalid_encoding \[0, 5\] - \[0, 6\]/);
  assert.match(tree, /string_content \[0, 6\] - \[0, 7\]/);
  assert.doesNotMatch(tree, /invalid_escape/);
});

test("A source fault interrupts a named escape at the last readable byte", () => {
  for (const { byte, reason } of [
    { byte: 0, reason: "invalid_character" },
    { byte: 255, reason: "invalid_encoding" },
  ]) {
    const tree = parse(
      Buffer.concat([
        Buffer.from('"\\N{LINE '),
        Buffer.from([byte]),
        Buffer.from('rest"'),
      ]),
    );
    assert.match(tree, /named_unicode_escape \[0, 1\] - \[0, 9\]/);
    assert.match(tree, /name: \(unicode_name \[0, 4\] - \[0, 9\]/);
    assert.ok(tree.includes(`${reason} [0, 9] - [0, 10]`));
    assert.match(tree, /string_content \[0, 10\] - \[0, 14\]/);
    assert.doesNotMatch(tree, /invalid_escape/);
  }
});

test("NUL before a compound statement, a chained target and a semicolon-separated assignment keeps each owner", () => {
  const tree = parse(
    "\u0000if ok: a=\u0000b=yield v;\u0000x+=\u0000v\nelse: pass",
  );
  assert.deepEqual(
    Array.from(
      tree.matchAll(/invalid_character \[0, ([0-9]+)\] - \[0, ([0-9]+)\]/g),
      (m) => m.slice(1),
    ),
    [
      ["0", "1"],
      ["10", "11"],
      ["21", "22"],
      ["25", "26"],
    ],
  );
  assert.match(tree, /target: \(identifier \[0, 11\] - \[0, 12\]/);
  assert.match(tree, /value: \(yield_expression /);
  assert.match(tree, /augmented_assignment /);
  assert.match(tree, /else_clause /);
});
