import assert from "node:assert/strict";
import { test } from "node:test";
import python from "@konomanoasa/tree-sitter-python";
import Parser from "tree-sitter";
import { createParser } from "./support/parser.js";

test("Soft keywords, method calls and formatted strings retain their contextual captures", () => {
  const parts = [
    ["match", "variable"],
    [" "],
    ["=", "operator"],
    [" "],
    ["1", "number"],
    ["\n"],
    ["match", "keyword.conditional"],
    [" "],
    ["value", "variable"],
    [":", "punctuation.delimiter"],
    ["\n    "],
    ["case", "keyword.conditional"],
    [" "],
    ["_", "character.special"],
    [":", "punctuation.delimiter"],
    [" "],
    ["pass", "keyword"],
    ["\n"],
    ["obj", "variable"],
    [".", "punctuation.delimiter"],
    ["run", "function.method.call"],
    ["(", "punctuation.bracket"],
    ["x", "variable.parameter"],
    ["=", "punctuation.delimiter"],
    ["1.5E-2", "number.float"],
    [")", "punctuation.bracket"],
    ["\n"],
    ["f", "string"],
    ["'", "punctuation.delimiter"],
    ["{", "punctuation.special"],
    ["x", "variable"],
    [":", "punctuation.delimiter"],
    ["{", "punctuation.special"],
    ["y", "variable"],
    ["}}", "punctuation.special"],
    ["'", "punctuation.delimiter"],
    ["\n"],
    ["x", "variable"],
    [" "],
    ["=", "operator"],
    [" "],
    ["'", "punctuation.delimiter"],
    ["\\xFF", "string.escape"],
    ["'", "punctuation.delimiter"],
    ["  "],
    ["# note", "comment"],
    ["\n"],
    ["0b10", "number"],
  ];
  const source = parts.map(([fragment]) => fragment).join("");
  const tree = createParser().parse(source);
  assert.ok(!tree.rootNode.hasError);
  const query = new Parser.Query(python, python.HIGHLIGHTS_QUERY);
  const actual = Array(source.length).fill("");
  for (const { name, node } of query.captures(tree.rootNode)) {
    actual.fill(name, node.startIndex, node.endIndex);
  }
  assert.deepEqual(
    actual,
    parts.flatMap(([fragment, name]) =>
      Array(fragment.length).fill(name ?? ""),
    ),
  );
});

function leafCaptures(source) {
  const root = createParser().parse(source).rootNode;
  assert.equal(root.hasError, false);
  const query = new Parser.Query(python, python.HIGHLIGHTS_QUERY);
  const final = new Map();
  for (const { node, name } of query.captures(root)) {
    assert.equal(node.childCount, 0);
    final.set(node.startIndex, [node.text, name]);
  }
  return [...final.values()];
}

test("Parameter and argument markers keep distinct captures from expression operators", () => {
  const source = [
    "def f(a, /, *, b=1): pass",
    "g = lambda a, /, *, b=1: a * b / 2 ** 3",
    "def h(*args, **kwargs): pass",
    "h(*args, b=2, **kwargs)",
  ].join("\n");
  assert.deepEqual(
    leafCaptures(source).filter(([text]) =>
      ["*", "**", "/", "="].includes(text),
    ),
    [
      ["/", "punctuation.delimiter"],
      ["*", "punctuation.delimiter"],
      ["=", "punctuation.delimiter"],
      ["=", "operator"],
      ["/", "punctuation.delimiter"],
      ["*", "punctuation.delimiter"],
      ["=", "punctuation.delimiter"],
      ["*", "operator"],
      ["/", "operator"],
      ["**", "operator"],
      ["*", "punctuation.special"],
      ["**", "punctuation.special"],
      ["*", "punctuation.special"],
      ["=", "punctuation.delimiter"],
      ["**", "punctuation.special"],
    ],
  );
});

test("Stars and equals use their owner in imports, exception groups, patterns and type declarations", () => {
  const source = [
    "from a import *",
    "try: pass\nexcept* E: pass",
    "head, *tail = [*xs, {**d}]",
    "match v:\n    case C(x=[*xs], y={**rest}): pass",
    "type Alias[*Ts = *tuple[int], **P = Params] = T",
    "a = b * c ** d",
  ].join("\n");
  assert.deepEqual(
    leafCaptures(source).filter(([text]) => ["*", "**", "="].includes(text)),
    [
      ["*", "character.special"],
      ["*", "keyword.exception"],
      ["*", "punctuation.special"],
      ["=", "operator"],
      ["*", "punctuation.special"],
      ["**", "punctuation.special"],
      ["=", "punctuation.delimiter"],
      ["*", "punctuation.special"],
      ["=", "punctuation.delimiter"],
      ["**", "punctuation.special"],
      ["*", "punctuation.special"],
      ["=", "punctuation.delimiter"],
      ["*", "punctuation.special"],
      ["**", "punctuation.special"],
      ["=", "punctuation.delimiter"],
      ["=", "operator"],
      ["=", "operator"],
      ["*", "operator"],
      ["**", "operator"],
    ],
  );
});

test("Loop headers and membership comparisons distinguish each in keyword", () => {
  const source =
    "for xs in groups:\n    [x for x in xs if x in allowed and x not in excluded]";
  assert.deepEqual(
    leafCaptures(source).filter(([text]) => text === "in"),
    [
      ["in", "keyword.repeat"],
      ["in", "keyword.repeat"],
      ["in", "keyword.operator"],
      ["in", "keyword.operator"],
    ],
  );
  for (const header of ["for x in xs: pass", "async for x in xs:\n    pass"]) {
    assert.deepEqual(
      leafCaptures(header).filter(([text]) => text === "in"),
      [["in", "keyword.repeat"]],
    );
  }
});

test("Numeric captures cover each prefix, digit run, separator, exponent and imaginary unit", () => {
  assert.deepEqual(leafCaptures("-0X_CA_FE + .5E-2_0 + 3e+4J"), [
    ["-", "operator"],
    ["0X", "number"],
    ["_", "number"],
    ["CA", "number"],
    ["_", "number"],
    ["FE", "number"],
    ["+", "operator"],
    [".", "number.float"],
    ["5", "number.float"],
    ["E", "number.float"],
    ["-", "number.float"],
    ["2", "number.float"],
    ["_", "number.float"],
    ["0", "number.float"],
    ["+", "operator"],
    ["3", "number"],
    ["e", "number"],
    ["+", "number"],
    ["4", "number"],
    ["J", "number"],
  ]);
});

test("Unicode escape leaves keep their escape capture next to replacement field braces", () => {
  assert.deepEqual(leafCaptures("f'\\N{LINE FEED}{x:\\N{SPACE}}'"), [
    ["f", "string"],
    ["'", "punctuation.delimiter"],
    ["\\N", "string.escape"],
    ["{", "string.escape"],
    ["LINE FEED", "string.escape"],
    ["}", "string.escape"],
    ["{", "punctuation.special"],
    ["x", "variable"],
    [":", "punctuation.delimiter"],
    ["\\N", "string.escape"],
    ["{", "string.escape"],
    ["SPACE", "string.escape"],
    ["}", "string.escape"],
    ["}", "punctuation.special"],
    ["'", "punctuation.delimiter"],
  ]);
});
