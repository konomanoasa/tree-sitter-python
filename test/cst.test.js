import assert from "node:assert/strict";
import { after, before, test } from "node:test";
import { buildParser, createTreeSitter } from "../scripts/tree-sitter.js";
import nodeTypes from "../src/node-types.json" with { type: "json" };
import { snapshot } from "./support/cst.js";
import { createParser } from "./support/parser.js";

const runner = createTreeSitter();
after(() => runner.close());

let library;
before(() => {
  library = buildParser(runner);
});

function parse(input, edits = [], expectedStatus = 0) {
  const result = runner.run(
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
  ]) {
    const root = checkBufferSizes(parser, source, true);
    assert.deepEqual(
      root.descendantsOfType("identifier").map((node) => node.text),
      identifiers,
      source,
    );
  }
});

test("format fields separate delimiters, conversion spellings, nested fields and continuous format text", () => {
  const parser = createParser();
  const leaves = (node) =>
    node.childCount ? node.children.flatMap(leaves) : [node.text];
  for (const [body, expected] of Object.entries({
    "{2:03d}": ["{", "2", ":", "03d", "}"],
    "{x:>8}": ["{", "x", ":", ">8", "}"],
    "{ x = !r:>8}": ["{", "x", "=", "!", "r", ":", ">8", "}"],
    "{x!𝐫:>8}": ["{", "x", "!", "𝐫", ":", ">8", "}"],
    "{x:>10.{p}f}": ["{", "x", ":", ">10.", "{", "p", "}", "f", "}"],
    "{x:ab\\x41cd}": ["{", "x", ":", "ab", "\\x", "41", "cd", "}"],
    "{𝒜:>8}": ["{", "𝒜", ":", ">8", "}"],
  })) {
    const source = `f'${body}'`;
    for (const bufferSize of [2, 32768]) {
      const root = parser.parse(source, null, { bufferSize }).rootNode;
      assert.equal(root.hasError, false, source);

      assert.deepEqual(
        leaves(root.descendantsOfType("replacement_field")[0]),
        expected,
        source,
      );
    }
  }
});

test("A field lookup returns the first direct child with that field or null", () => {
  const parser = createParser();
  const fields = new Set(
    nodeTypes.flatMap(({ fields = {} }) => Object.keys(fields)),
  );
  const visit = (node) => {
    const first = new Map();
    node.children.forEach((child, index) => {
      const field = node.fieldNameForChild(index);
      if (!first.has(field)) first.set(field, child);
    });
    for (const field of fields)
      assert.equal(
        node.childForFieldName(field)?.id,
        first.get(field)?.id,
        `${field} of ${node.text}`,
      );
    node.children.forEach(visit);
  };
  for (const source of [
    "from __future__ import a as b",
    "type X[A: T, *B = 1, **C = 2] = a or b and not c",
    "def f[A](a, b: T = 1, *c, d, **e): return -a + b ** c",
    "f(lambda a, b=1, *c, d=2, **e: a.__debug__)",
    "def f(a): return lambda b=1: lambda *c: lambda **d: b",
    "with (a): pass",
    "(__debug__): T",
    "try: pass\nexcept a, b: pass\nelse: pass",
    "match a:\n    case (1 | 2) as b if c: pass\n    case _ as d: pass",
  ]) {
    const root = parser.parse(source).rootNode;
    assert.equal(root.hasError, false, source);
    visit(root);
  }
});

test("The node types require a statement in every suite", () => {
  const suite = nodeTypes.find(({ type }) => type === "suite");
  assert.equal(suite?.children?.required, true);
});
