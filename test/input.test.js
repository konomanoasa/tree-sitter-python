import assert from "node:assert/strict";
import { test } from "node:test";
import { snapshot } from "./support/cst.js";
import { createCliParser, createParser } from "./support/parser.js";

const parse = createCliParser();

test("A UTF-8 BOM and CRLF retain the byte columns of a multibyte assignment", () => {
  const tree = parse("\uFEFF値 = 1\r\n");
  assert.match(tree, /target: \(identifier \[0, 3\] - \[0, 6\]/);
  assert.match(tree, /value: \(integer \[0, 9\] - \[0, 10\]/);
});

test("U+FEFF after the start of the source is text of strings and comments only", () => {
  const parser = createParser();
  for (const [source, type, text] of [
    ["# a\uFEFFb\n", "comment_content", " a\uFEFFb"],
    ["'a\uFEFFb'\n", "string_content", "a\uFEFFb"],
    ["f'{a:b\uFEFFc}'\n", "format_text", "b\uFEFFc"],
  ]) {
    const root = parser.parse(source).rootNode;
    assert.equal(root.hasError, false, source);
    const leaf = root.descendantForIndex(source.indexOf("\uFEFF"));
    assert.deepEqual([leaf.type, leaf.text], [type, text], source);
  }
  for (const source of ["a\uFEFF\n", "\n\uFEFFa\n", "b'\uFEFF'\n"])
    assert.equal(parser.parse(source).rootNode.hasError, true, source);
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

function checkBufferSizes(parser, source, expectedError) {
  const whole = parser.parse(source).rootNode;
  assert.equal(whole.hasError, expectedError, source);
  const expected = snapshot(whole);
  for (let bufferSize = 2; bufferSize <= source.length + 1; bufferSize++) {
    const root = parser.parse(source, null, { bufferSize }).rootNode;
    const message = `${JSON.stringify(source)} with bufferSize ${bufferSize}`;
    assert.equal(root.hasError, expectedError, message);
    assert.deepEqual(snapshot(root), expected, message);
  }
  return whole;
}

test("Splitting a UTF-16 pair preserves the enclosing leaf", () => {
  const parser = createParser();
  for (const [source, expected] of [
    ["a𝒜b = 1\n", "a𝒜b"],
    ["import a𝒜b\n", "a𝒜b"],
    ["x = rb𝒜\n", "rb𝒜"],
    ["x = and𝐱\n", "and𝐱"],
    ["x = a and 𝐱\n", "𝐱"],
    ["import a as 𝐩e\n", "𝐩e"],
    ["x = __𝐝ebug__\n", "__𝐝ebug__"],
    ['x = "a😀b"\n', "a😀b"],
    ["x = '\\N{A𝐀B}'\n", "A𝐀B"],
    ["#a日本😀éz\n", "a日本😀éz"],
  ]) {
    const root = checkBufferSizes(parser, source, false);
    const index = source.search(/[\ud800-\udbff]/);
    assert.equal(root.descendantForIndex(index).text, expected, source);
  }
});

test("A UTF-16 buffer boundary cannot turn the start of a longer word into a keyword", () => {
  const parser = createParser();
  for (const [source, word] of [
    ["x = a and𝐱", "and𝐱"],
    ["x = (a)and𝐱", "and𝐱"],
    ["x = a if𝐱 else b", "if𝐱"],
    ["import a as𝐩e", "as𝐩e"],
    ["from m import𝐱", "import𝐱"],
    ["match a:\n    case𝐱: pass", "case𝐱"],
    ["x = a and𝟘", "and𝟘"],
  ]) {
    const root = checkBufferSizes(parser, source, true);
    const start = source.indexOf(word);
    assert.ok(start >= 0, source);
    const node = root.descendantForIndex(start);
    assert.equal(node.type, "identifier", source);
    assert.equal(node.text, word, source);
  }
});

test("Splitting a UTF-16 pair in a rejected word preserves identifiers and error ranges", () => {
  const parser = createParser();
  for (const { source, identifiers } of [
    { source: "Tr𝐮e = 1\n", identifiers: ["Tr𝐮", "e"] },
    { source: "x = 𝐍o𝐧e\n", identifiers: ["x", "𝐍o𝐧", "e"] },
    { source: "x = rb😀'a'\n", identifiers: ["x", "rb"] },
    { source: "(𝐚 𝐛,\n", identifiers: ["𝐚", "𝐛"] },
  ]) {
    const root = checkBufferSizes(parser, source, true);
    assert.deepEqual(
      root.descendantsOfType("identifier").map((node) => node.text),
      identifiers,
      source,
    );
  }
});

test("NUL cannot separate a target from its value or a chained assignment", () => {
  const parser = createParser();
  for (const input of ["x = \0v", "x = \0y = z"])
    assert.equal(parser.parse(input).rootNode.hasError, true, input);
});
