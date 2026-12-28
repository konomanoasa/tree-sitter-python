import assert from "node:assert/strict";
import { readFileSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import python from "@konomanoasa/tree-sitter-python";
import Parser from "tree-sitter";
import { createTreeSitter, root } from "../scripts/tree-sitter.js";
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
    ["\\x", "string.escape"],
    ["FF", "string.escape"],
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

function leafCaptures(source, { broken = false } = {}) {
  const root = createParser().parse(source).rootNode;
  assert.equal(root.hasError, broken);
  const query = new Parser.Query(python, python.HIGHLIGHTS_QUERY);
  const final = new Map();
  for (const { node, name } of query.captures(root)) {
    assert.equal(node.childCount, 0);
    final.set(node.startIndex, [node.text, name]);
  }
  return [...final.values()];
}

test("Only functions defined directly in a class body receive the method capture", () => {
  const source = [
    "@trace",
    "def standalone(self): pass",
    "class Outer:",
    "    def run(self):",
    "        def helper(): pass",
    "    async def fetch(client): pass",
    "    @staticmethod",
    "    def build(): pass",
    "    @trace",
    "    async def load(): pass",
    "    if ready:",
    "        def guarded(): pass",
    "    try:",
    "        @trace",
    "        def optional(): pass",
    "    except ImportError: pass",
    "    class Inner:",
    "        def nested(self): pass",
  ].join("\n");
  assert.deepEqual(
    leafCaptures(source).filter(([, name]) => name.startsWith("function")),
    [
      ["standalone", "function"],
      ["run", "function.method"],
      ["helper", "function"],
      ["fetch", "function.method"],
      ["build", "function.method"],
      ["load", "function.method"],
      ["guarded", "function"],
      ["optional", "function"],
      ["nested", "function.method"],
    ],
  );
});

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

test("Each relative import dot is a delimiter and an expression ellipsis is a constant", () => {
  const source = "from ...pkg import values\nvalues[...]";
  assert.deepEqual(
    leafCaptures(source).filter(([text]) => text === "." || text === "..."),
    [
      [".", "punctuation.delimiter"],
      [".", "punctuation.delimiter"],
      [".", "punctuation.delimiter"],
      ["...", "constant.builtin"],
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

test("Generator returns, loop transfers and type parameters use their declaration context", () => {
  const source = [
    "def items[T](xs):",
    "    for x in xs:",
    "        if x: continue",
    "        break",
    "    yield from xs",
    "async def f(): return await g()",
  ].join("\n");
  assert.deepEqual(
    leafCaptures(source).filter(
      ([, name]) => name.startsWith("keyword") || name === "type.definition",
    ),
    [
      ["def", "keyword.function"],
      ["T", "type.definition"],
      ["for", "keyword.repeat"],
      ["in", "keyword.repeat"],
      ["if", "keyword.conditional"],
      ["continue", "keyword"],
      ["break", "keyword"],
      ["yield", "keyword.return"],
      ["from", "keyword.return"],
      ["async", "keyword.coroutine"],
      ["def", "keyword.function"],
      ["return", "keyword.return"],
      ["await", "keyword.coroutine"],
    ],
  );
});

test("Keywords shared by several constructs take the capture of their owner", () => {
  const source = [
    "from a import b as c",
    "import d as e",
    "for x in xs: pass\nelse: pass",
    "while x: pass\nelse: pass",
    "try: raise x from y\nexcept E as e: pass\nelse: pass",
    "try: pass\nexcept* E as e: pass",
    "if x: pass\nelse: y = a if b else c",
    "with x as y: pass",
    "match x:\n    case [y] as z if y: pass",
    "[x for x in xs if x]",
  ].join("\n");
  assert.deepEqual(
    leafCaptures(source).filter(([text]) =>
      ["as", "else", "from", "if"].includes(text),
    ),
    [
      ["from", "keyword.import"],
      ["as", "keyword.import"],
      ["as", "keyword.import"],
      ["else", "keyword.repeat"],
      ["else", "keyword.repeat"],
      ["from", "keyword.exception"],
      ["as", "keyword.exception"],
      ["else", "keyword.exception"],
      ["as", "keyword.exception"],
      ["if", "keyword.conditional"],
      ["else", "keyword.conditional"],
      ["if", "keyword.conditional.ternary"],
      ["else", "keyword.conditional.ternary"],
      ["as", "keyword"],
      ["as", "keyword"],
      ["if", "keyword.conditional"],
      ["if", "keyword.conditional"],
    ],
  );
});

test("Tokens without their owner keep only the capture that every owner shares", () => {
  for (const { source, expected } of [
    {
      source: "from a import (",
      expected: [
        ["from", "keyword"],
        ["a", "module"],
        ["import", "keyword.import"],
        ["(", "punctuation.bracket"],
      ],
    },
    {
      source: "x: a else",
      expected: [
        ["x", "variable"],
        [":", "punctuation.delimiter"],
        ["a", "variable"],
        ["else", "keyword"],
      ],
    },
    {
      source: "x in",
      expected: [
        ["x", "variable"],
        ["in", "keyword"],
      ],
    },
    {
      source: "x = 0b",
      expected: [
        ["x", "variable"],
        ["0b", "number"],
      ],
    },
    {
      source: "del ...",
      expected: [
        ["del", "keyword"],
        ["...", "constant.builtin"],
      ],
    },
    { source: "x = {**", expected: [["x", "variable"]] },
    { source: "x.", expected: [["x", "variable"]] },
    {
      source: "'\\N'",
      expected: [
        ["'", "punctuation.delimiter"],
        ["\\N", "string.escape"],
        ["'", "punctuation.delimiter"],
      ],
    },
  ]) {
    assert.deepEqual(leafCaptures(source, { broken: true }), expected, source);
  }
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

test("Both inequality spellings receive the operator capture", () => {
  for (const [preamble, operator] of [
    ["", "!="],
    ["from __future__ import barry_as_FLUFL\n", "<>"],
  ]) {
    const captures = leafCaptures(`${preamble}x ${operator} y`);
    assert.deepEqual(
      captures.filter(([text]) => text === operator),
      [[operator, "operator"]],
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

test("numeric escape arguments stop before ordinary digits and field delimiters", () => {
  assert.deepEqual(leafCaptures("f'\\1012\\x414\\u0041{x:\\U00000041}'"), [
    ["f", "string"],
    ["'", "punctuation.delimiter"],
    ["\\", "string.escape"],
    ["101", "string.escape"],
    ["2", "string"],
    ["\\x", "string.escape"],
    ["41", "string.escape"],
    ["4", "string"],
    ["\\u", "string.escape"],
    ["0041", "string.escape"],
    ["{", "punctuation.special"],
    ["x", "variable"],
    [":", "punctuation.delimiter"],
    ["\\U", "string.escape"],
    ["00000041", "string.escape"],
    ["}", "punctuation.special"],
    ["'", "punctuation.delimiter"],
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

test("the CLI validates capture names and renders match as an assignment target", () => {
  using runner = createTreeSitter();
  const captures = join(runner.directory, "captures.txt");
  const { valid_captures } = JSON.parse(
    readFileSync(join(root, ".tsqueryrc.json"), "utf8"),
  );
  const names = Object.keys(valid_captures.highlights);
  writeFileSync(captures, `${names.join("\n")}\n`);
  const firstThemeColor = 17;
  const config = JSON.parse(readFileSync(runner.configPath, "utf8"));
  config.theme = Object.fromEntries(
    names.map((name, index) => [name, index + firstThemeColor]),
  );
  writeFileSync(runner.configPath, JSON.stringify(config));
  const result = runner.run(
    [
      "highlight",
      "--check",
      "--captures-path",
      captures,
      "--config-path",
      runner.configPath,
      "--html",
      "--layout",
      "fragment",
      "--style",
      "classes",
      "--scope",
      "source.python",
    ],
    {
      input: "match = 1\n",
    },
  );
  assert.ifError(result.error);
  assert.equal(result.status, 0, result.stderr);
  const code = result.stdout.match(/<pre><code>(.*?)<[/]code><[/]pre>/s);
  assert.ok(code, result.stdout);
  const spans = code[1].matchAll(
    /<span class='([^']+)'>([^<]+)<[/]span>|([^<]+)/g,
  );
  assert.deepEqual(
    Array.from(spans, ([, classes = "", text, plain]) => [
      classes.replaceAll(" ", "."),
      (text ?? plain)
        .replaceAll("&lt;", "<")
        .replaceAll("&gt;", ">")
        .replaceAll("&amp;", "&"),
    ]),
    [
      ["variable", "match"],
      ["", " "],
      ["operator", "="],
      ["", " "],
      ["number", "1"],
    ],
  );
});
