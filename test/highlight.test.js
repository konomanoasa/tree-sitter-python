import assert from "node:assert/strict";
import { test } from "node:test";
import python from "@konomanoasa/tree-sitter-python";
import Parser from "tree-sitter";
import { createParser } from "./support/parser.js";

test("Final captures keep soft keywords, call sites and leaves inside syntax issues distinct", () => {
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
    ["=", "operator"],
    ["1.5E-2", "number.float"],
    [")", "punctuation.bracket"],
    ["\n"],
    ["f'", "string"],
    ["{", "punctuation.special"],
    ["x", "variable"],
    [":", "punctuation.delimiter"],
    ["{", "punctuation.special"],
    ["y", "variable"],
    [":", "punctuation.delimiter"],
    ["{", "punctuation.special"],
    ["z", "variable"],
    ["}}}", "punctuation.special"],
    ["'", "string"],
    ["\n"],
    ["x", "variable"],
    [" "],
    ["=", "operator"],
    [" "],
    ["'", "string"],
    ["\\xF"],
    ["'", "string"],
    ["  "],
    ["# note", "comment"],
    ["\n"],
    ["0b10", "number"],
    ["23"],
    ["0", "number"],
    ["4"],
    ["\n"],
    ["value", "variable"],
    [" "],
    ["=", "operator"],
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
  assert.deepEqual(leafCaptures("f'\\N{LINE FEED}{x:\\N{}}'"), [
    ["f", "string"],
    ["'", "string"],
    ["\\N", "string.escape"],
    ["{", "string.escape"],
    ["LINE FEED", "string.escape"],
    ["}", "string.escape"],
    ["{", "punctuation.special"],
    ["x", "variable"],
    [":", "punctuation.delimiter"],
    ["\\N", "string.escape"],
    ["{", "string.escape"],
    ["}", "string.escape"],
    ["}", "punctuation.special"],
    ["'", "string"],
  ]);
});
