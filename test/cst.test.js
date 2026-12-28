import assert from "node:assert/strict";
import { test } from "node:test";
import nodeTypes from "../src/node-types.json" with { type: "json" };
import { createCliParser, createParser } from "./support/parser.js";

const parse = createCliParser();

test("Recovery after a quoted line and a comment is stable on a fresh parse", () => {
  for (const source of [';"\n }', ";# +\n }\n", '}f"{@"x}"a'])
    assert.equal(parse(source, [], 1), parse(source, [], 1));
});

test("Recovery at physical line boundaries is deterministic in separate fresh parses", () => {
  for (const input of [" *{x=1\ndef:0", "*{x=1\ndef:0", "x =\nelse: pass"]) {
    assert.equal(parse(input, [], 1), parse(input, [], 1));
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
