import assert from "node:assert/strict";
import { test } from "node:test";
import { buildParser, createTreeSitter } from "../scripts/tree-sitter.js";
import { snapshot } from "./support/cst.js";
import { createParser, editSource } from "./support/parser.js";

const before = "before = 0";
const after = "after = 2";
const both = [before, after];

const cases = [
  ...[
    { place: "in a trailing comment", statement: "x = 1  # ab", at: [1, 10] },
    { place: "at the end of a comment", statement: "# a", at: [1, 3] },
    { place: "in a short string", statement: "x = 'ab'", at: [1, 6] },
    {
      place: "in a triple-quoted string",
      statement: "x = '''ab\nc'''",
      at: [1, 8],
    },
    {
      place: "before a field's closing brace",
      statement: "x = f'{v}'",
      at: [1, 8],
    },
    { place: "in format text", statement: "x = t'{v:ab}'", at: [1, 10] },
    {
      place: "in place of a closing quote",
      statement: "x = 'a'",
      at: [1, 6],
      remove: "'",
    },
    {
      place: "in place of a closing quote before a closing parenthesis",
      statement: "fn('a')",
      at: [1, 5],
      remove: "'",
    },
    {
      place: "in place of a closing quote before a call's final line",
      statement: "fn('a'\n)",
      at: [1, 5],
      remove: "'",
    },
  ].map(({ place, ...edit }) => ({
    name: `A NUL ${place} preserves both neighboring assignments`,
    ...edit,
    insert: "\0",
    kept: both,
    nodes: [],
  })),
  {
    name: "A NUL before an escaped quote and a continued line leaves the first hash in the string",
    statement: "x = 'a\\'\\\n# inside' # tail",
    at: [1, 6],
    insert: "\0",
    kept: both,
    nodes: [
      ["string_literal", "'a\0\\'\\\n# inside'"],
      ["comment", "# tail"],
    ],
  },
  {
    name: "A newline ends a short string and its unfinished format specification",
    statement: "x = f'{v:a}'",
    at: [1, 10],
    remove: "}'",
    kept: both,
  },
  {
    name: "A newline ends a short string and its unfinished nested format specifications",
    statement: "x = t'{v:{w:a}}'",
    at: [1, 13],
    remove: "}}'",
    kept: both,
  },
  {
    name: "A closing quote after an unfinished format specification keeps the call's closing parenthesis",
    statement: "fn(f'{v:a}')",
    at: [1, 9],
    remove: "}",
    kept: both,
    nodes: [["argument_list", "(f'{v:a')"]],
  },
  {
    name: "Closing triple quotes end a string with an unfinished format specification",
    statement: "x = f'''{v:a\n}'''",
    at: [2, 0],
    remove: "}",
    kept: both,
  },
  {
    name: "A line resembling an assignment stays in an unfinished triple-quoted string",
    statement: 'x = """a"""',
    at: [1, 8],
    remove: '"""',
    kept: [before],
    nodes: [["string_content", `a\n${after}\n`]],
  },
  {
    name: "A NUL between closing triple quotes keeps the next line in the string",
    statement: 'x = """a"""',
    at: [1, 10],
    insert: "\0",
    kept: [before],
    nodes: [["string_content", `"\n${after}\n`]],
  },
  {
    name: "Excess top-level indentation preserves both neighboring assignments",
    statement: "value = 1",
    at: [1, 0],
    insert: "    ",
    kept: both,
  },
  {
    name: "An inconsistent dedent preserves the assignments before and after the suite",
    statement: "if ready:\n    pass\nvalue = 1",
    at: [3, 0],
    insert: "  ",
    kept: both,
  },
  {
    name: "An assignment outdented to the case header level preserves both neighbors of match",
    statement:
      "match subject:\n    case True:\n        pass\n        value = 1",
    at: [4, 0],
    remove: "    ",
    kept: both,
  },
  {
    name: "An overindented second case preserves both neighbors of match",
    statement: "match x:\n    case 1: pass\n    case 2: pass",
    at: [3, 0],
    insert: "    ",
    kept: both,
  },
  {
    name: "A missing colon on the second case leaves its body in the clause",
    statement: "match x:\n    case 1: pass\n    case 2:\n        pass",
    at: [3, 10],
    remove: ":",
    kept: both,
    nodes: [["case_clause", "case 2\n        pass\n"]],
  },
  ...[
    ["if_statement", "if ready"],
    ["while_statement", "while a == 1"],
    ["for_statement", "for a in b"],
    ["with_statement", "with a as b"],
    ["function_definition", "def f(a) -> b"],
    ["class_definition", "class C(a)"],
    ["match_statement", "match a", "case b: pass"],
  ].map(([type, header, body = "c = 1"]) => ({
    name: `A missing colon after "${header}" leaves its body in the statement`,
    statement: `${header}:\n    ${body}`,
    at: [1, header.length],
    remove: ":",
    kept: both,
    nodes: [[type, `${header}\n    ${body}\n`]],
  })),
  ...[
    ["if_statement", "if a:\n    b = 1\n", "elif_clause", "elif b"],
    ["try_statement", "try:\n    a = 1\n", "except_clause", "except E"],
    [
      "try_statement",
      "try:\n    a = 1\nexcept E:\n    b = 1\n",
      "else_clause",
      "else",
    ],
    ["try_statement", "try:\n    a = 1\n", "finally_clause", "finally"],
  ].map(([type, start, clause, header]) => ({
    name: `A missing colon after "${header}" leaves its body in the clause`,
    statement: `${start}${header}:\n    c = 1`,
    at: [start.split("\n").length, header.length],
    remove: ":",
    kept: both,
    nodes: [
      [type, `${start}${header}\n    c = 1\n`],
      [clause, `${header}\n    c = 1\n`],
    ],
  })),
  {
    name: "A missing colon after try leaves its body and clause in the statement",
    statement: "try:\n    c = 1\nexcept E:\n    d = 1",
    at: [1, 3],
    remove: ":",
    kept: both,
    nodes: [["try_statement", "try\n    c = 1\nexcept E:\n    d = 1\n"]],
  },
  {
    name: "A try statement still without a clause preserves both neighbors",
    statement: "try:\n    a\nfinally:\n    b",
    at: [2, 5],
    remove: "\nfinally:\n    b",
    kept: both,
  },
  {
    name: "A misspelled except keyword before an else clause preserves both neighbors of try",
    statement: "try:\n    a\nexcept E:\n    b\nelse:\n    c",
    at: [3, 2],
    remove: "c",
    kept: both,
  },
  {
    name: "A closing parenthesis after a missing operand ends the multiline call",
    statement: "value = fn(\n    x + y\n)",
    at: [2, 7],
    remove: " y",
    kept: both,
    nodes: [["argument_list", "(\n    x +\n)"]],
  },
  {
    name: "After a stray closing parenthesis a continuation, a string and a comment keep their boundaries",
    statement: "value, \\\n 'quoted ) # text' # tail",
    at: [1, 5],
    remove: ",",
    insert: ")",
    kept: both,
    nodes: [
      ["line_continuation", "\\\n"],
      ["string_literal", "'quoted ) # text'"],
      ["comment", "# tail"],
    ],
  },
  {
    name: "A closing parenthesis after a missing bracket ends the call",
    statement: "fn([a])",
    at: [1, 5],
    remove: "]",
    kept: both,
  },
  {
    name: "A stray bracket among parameters leaves the function whole",
    statement: "def f(a, b=1):\n    return a",
    at: [1, 7],
    insert: "]",
    kept: both,
    nodes: [["function_definition", "def f(a], b=1):\n    return a\n"]],
  },
  ...["]", "}"].map((symbol) => ({
    name: `A stray ${symbol} before the end of the parameters leaves the function whole`,
    statement: "def f(a, b):\n    c = 1\n    d = 2",
    at: [1, 10],
    insert: symbol,
    kept: both,
    nodes: [
      ["function_definition", `def f(a, b${symbol}):\n    c = 1\n    d = 2\n`],
    ],
  })),
  {
    name: "A bracket in place of the parenthesis after parameters leaves the outer function whole",
    statement:
      "def f():\n    a = 1\n    def g(b):\n        c = 2\n        d = 3\n    e = 4",
    at: [3, 11],
    remove: ")",
    insert: "]",
    kept: both,
    nodes: [
      ["assignment", "e = 4"],
      [
        "function_definition",
        "def f():\n    a = 1\n    def g(b]:\n        c = 2\n        d = 3\n    e = 4\n",
      ],
    ],
  },
  {
    name: "A stray bracket in a multiline call leaves the next argument in the call",
    statement: "fn(\n    a,\n    b,\n    c,\n)",
    at: [3, 5],
    insert: "]",
    kept: both,
    nodes: [["argument_list", "(\n    a,\n    b],\n    c,\n)"]],
  },
  ...[
    ["x = [a +", "]"],
    ["x = {a: b +", "}"],
    ["x = f'{a +", "}'"],
  ].map(([start, end]) => ({
    name: `A missing operand before ${end} leaves the assignment whole`,
    statement: `${start} c${end}`,
    at: [1, start.length],
    remove: " c",
    kept: both,
    nodes: [["assignment", `${start}${end}`]],
  })),
  {
    name: "A comment after a stray bracket keeps its quotes",
    statement: "x = a  # '''",
    at: [1, 5],
    insert: "]",
    kept: both,
    nodes: [["comment", "# '''"]],
  },
  {
    name: "An unclosed string before an indented argument leaves the call whole",
    statement: "fn('a',\n    b)",
    at: [1, 5],
    remove: "'",
    kept: both,
    nodes: [["argument_list", "('a,\n    b)"]],
  },
  {
    name: "A missing bracket in an assignment target preserves both neighbors",
    statement: "x[a] = 1",
    at: [1, 3],
    remove: "]",
    kept: both,
  },
  {
    name: "A missing closing brace in a replacement field preserves both neighbors",
    statement: "x = f'{v}'",
    at: [1, 8],
    remove: "}",
    kept: both,
  },
  {
    name: "An unclosed call leaves the next statement of its function",
    statement: "def f(a):\n    x = fn(a)\n    return x",
    at: [2, 12],
    remove: ")",
    kept: both,
    nodes: [["return_statement", "return x"]],
  },
  {
    name: "An unclosed call leaves the assignment after it in the function",
    statement: "def f():\n    fn(a)\n    b = 1\n    c = 2",
    at: [2, 8],
    remove: ")",
    kept: both,
    nodes: [
      ["assignment", "b = 1"],
      ["function_definition", "def f():\n    fn(a\n    b = 1\n    c = 2\n"],
    ],
  },
  {
    name: "An unclosed call that ends in a comma leaves the else clause after it in the statement",
    statement: "if a:\n    fn(b,)\nelse:\n    c = 1",
    at: [2, 9],
    remove: ")",
    kept: both,
    nodes: [["else_clause", "else:\n    c = 1\n"]],
  },
  {
    name: "An unclosed list leaves the assignment after a blank line and a comment",
    statement: "x = [a, b]\n\n    # c\ny = 1",
    at: [1, 9],
    remove: "]",
    kept: both,
    nodes: [["assignment", "y = 1"]],
  },
  {
    name: "A missing comma before an indented item leaves the list whole",
    statement: "x = [\n    a,\n    b,\n]",
    at: [2, 5],
    remove: ",",
    kept: both,
    nodes: [["list", "[\n    a\n    b,\n]"]],
  },
  {
    name: "An unclosed call in the first of two methods leaves the class whole",
    statement:
      "class C:\n    def f(self):\n        fn(a)\n    def g(self):\n        return 1",
    at: [3, 12],
    remove: ")",
    kept: both,
    nodes: [
      [
        "class_definition",
        "class C:\n    def f(self):\n        fn(a\n    def g(self):\n        return 1\n",
      ],
    ],
  },
  {
    name: "An unclosed call under three blocks that each have an earlier statement preserves both neighbors of the class",
    statement:
      "class C:\n    def m(self):\n        a = 1\n        for b in c:\n            d = 1\n            if e:\n                f = 1\n                fn(g)",
    at: [8, 20],
    remove: ")",
    kept: both,
  },
  {
    name: "A broken first statement in a loop leaves the loop and its function whole",
    statement:
      "def f():\n    a = 1\n    while b:\n        c = 2\n        d = 3\n    e = 4",
    at: [4, 12],
    insert: ":",
    kept: both,
    nodes: [
      ["while_statement", "while b:\n        c = :2\n        d = 3\n"],
      [
        "function_definition",
        "def f():\n    a = 1\n    while b:\n        c = :2\n        d = 3\n    e = 4\n",
      ],
    ],
  },
  {
    name: "A misspelled loop header leaves the statements after its body in the function",
    statement: "def f():\n    while a:\n        b = 1\n    c = 2\n    d = 3",
    at: [2, 5],
    remove: "h",
    kept: both,
    nodes: [
      ["assignment", "d = 3"],
      [
        "function_definition",
        "def f():\n    wile a:\n        b = 1\n    c = 2\n    d = 3\n",
      ],
    ],
  },
  {
    name: "A misspelled except keyword leaves the finally clause in the statement",
    statement:
      "def f():\n    try:\n        a = 1\n    except E:\n        b = 2\n    finally:\n        c = 3\n    d = 4",
    at: [4, 6],
    remove: "c",
    kept: both,
    nodes: [
      ["finally_clause", "finally:\n        c = 3\n"],
      [
        "function_definition",
        "def f():\n    try:\n        a = 1\n    exept E:\n        b = 2\n    finally:\n        c = 3\n    d = 4\n",
      ],
    ],
  },
  {
    name: "A quote before a method's header leaves the class whole",
    statement:
      "class C:\n    a = 1\n    def f(self):\n        b = 2\n    def g(self):\n        c = 3",
    at: [3, 4],
    insert: "'",
    kept: both,
    nodes: [
      ["function_definition", "def g(self):\n        c = 3\n"],
      [
        "class_definition",
        "class C:\n    a = 1\n    'def f(self):\n        b = 2\n    def g(self):\n        c = 3\n",
      ],
    ],
  },
  {
    name: "A clause header reduced to its colon leaves the function whole",
    statement:
      "def f():\n    try:\n        a = 1\n    finally:\n        b = 2\n    c = 3",
    at: [4, 4],
    remove: "finally",
    kept: both,
    nodes: [
      [
        "function_definition",
        "def f():\n    try:\n        a = 1\n    :\n        b = 2\n    c = 3\n",
      ],
    ],
  },
  {
    name: "An else clause without its statement leaves the function whole",
    statement:
      "def f():\n    a = 1\n    b = 2\n    if x:\n        c = 3\n    d = 4",
    at: [4, 4],
    remove: "if x",
    insert: "else",
    kept: both,
    nodes: [
      ["assignment", "c = 3"],
      [
        "function_definition",
        "def f():\n    a = 1\n    b = 2\n    else:\n        c = 3\n    d = 4\n",
      ],
    ],
  },
  ...[")", "("].map((symbol) => ({
    name: `A stray ${symbol} before an else clause leaves the clauses in their statement`,
    statement:
      "def f():\n    try:\n        a = 1\n    except E:\n        b = 2\n    else:\n        c = 3\n    finally:\n        d = 4\n    e = 5",
    at: [6, 4],
    insert: symbol,
    kept: both,
    nodes: [
      ["else_clause", "else:\n        c = 3\n"],
      ["finally_clause", "finally:\n        d = 4\n"],
      [
        "function_definition",
        `def f():\n    try:\n        a = 1\n    except E:\n        b = 2\n    ${symbol}else:\n        c = 3\n    finally:\n        d = 4\n    e = 5\n`,
      ],
    ],
  })),
  {
    name: "A try statement still without a clause leaves the statements after it in the function",
    statement:
      "def f():\n    try:\n        a = 1\n        b = 2\n    finally: pass\n    c = 3\n    d = 4",
    at: [4, 13],
    remove: "\n    finally: pass",
    kept: both,
    nodes: [
      ["assignment", "c = 3"],
      [
        "function_definition",
        "def f():\n    try:\n        a = 1\n        b = 2\n    c = 3\n    d = 4\n",
      ],
    ],
  },
  {
    name: "A broken statement in a finally clause leaves the statements after try in the function",
    statement:
      "def f():\n    try:\n        a = 1\n    finally:\n        b = 2\n    c = 3\n    d = 4",
    at: [5, 12],
    insert: ")",
    kept: both,
    nodes: [
      [
        "function_definition",
        "def f():\n    try:\n        a = 1\n    finally:\n        b = )2\n    c = 3\n    d = 4\n",
      ],
    ],
  },
  ...["except E:", "finally:"].map((header) => ({
    name: `${header} without a body leaves the statements after it in the function`,
    statement: `def f():\n    try:\n        a\n    ${header} pass\n    b = 1\n    c = 2`,
    at: [4, 4 + header.length],
    remove: " pass",
    kept: both,
    nodes: [
      ["assignment", "b = 1"],
      [
        "function_definition",
        `def f():\n    try:\n        a\n    ${header}\n    b = 1\n    c = 2\n`,
      ],
    ],
  })),
  {
    name: "An except header without a body before a finally clause leaves the try statement whole",
    statement: "try:\n    a = 1\nexcept E: pass\nfinally:\n    b = 2",
    at: [3, 9],
    remove: " pass",
    kept: both,
    nodes: [
      ["assignment", "a = 1"],
      ["try_statement", "try:\n    a = 1\nexcept E:\nfinally:\n    b = 2\n"],
    ],
  },
  {
    name: "A missing multiline call closer preserves both neighbors",
    statement: "value = fn(\n    x,\n    y)",
    at: [3, 5],
    remove: ")",
    kept: both,
  },
  {
    name: "An unclosed call in a method preserves the assignment before the class",
    statement: "class C:\n    def m(self):\n        fn(x,)",
    at: [3, 13],
    remove: ")",
    kept: [before],
  },
  {
    name: "A missing bracket before an except* header preserves both neighbors of try",
    statement:
      "try:\n    if a: pass\n    elif b:\n        x = [w]\nexcept* E: pass",
    at: [4, 14],
    remove: "]",
    kept: both,
  },
  {
    name: "Unclosed nested parentheses between functions preserve both neighbors",
    statement:
      "def first():\n    pass\n    call(((((\n        x,)))))\ndef second():\n    pass",
    at: [4, 10],
    remove: ")))))",
    kept: both,
  },
  {
    name: "A dictionary entry without its key leaves the dictionary whole",
    statement: "x = {\n    'a': 1,\n    'b': 2,\n}",
    at: [2, 4],
    remove: "'a'",
    kept: both,
    nodes: [["dictionary", "{\n    : 1,\n    'b': 2,\n}"]],
  },
  {
    name: "A comprehension without its iterable preserves both neighbors",
    statement: "x = [y for a, b in c]",
    at: [1, 15],
    remove: " in c]",
    kept: both,
  },
  {
    name: "A comprehension that ends in its iterable's call under four blocks preserves both neighbors of the class",
    statement:
      "class C:\n    def m(self):\n        for a in b:\n            if c:\n                x = [d for d in fn(e)]",
    at: [5, 36],
    remove: ")]",
    kept: both,
  },
  {
    name: "An unclosed parameter list before a body of one statement preserves both neighbors",
    statement: "def f(a):\n    return 1",
    at: [1, 7],
    remove: ")",
    kept: both,
  },
  {
    name: "An unclosed parameter list in a method preserves both neighbors of the class",
    statement: "class C:\n    def m(self, a, b, c):\n        pass",
    at: [2, 23],
    remove: ")",
    kept: both,
  },
  {
    name: "An unclosed parameter list before a decorated method preserves both neighbors of the class",
    statement:
      "class C:\n    def f(self, a, b):\n        pass\n    @d\n    def g(self):\n        pass",
    at: [2, 20],
    remove: "):\n        pass",
    kept: both,
  },
  {
    name: "An unclosed positional-only list before a function preserves both neighbors",
    statement: "def f(a, /):\n    pass\ndef g(a, b):\n    return a",
    at: [1, 10],
    remove: "):\n    pass",
    kept: both,
  },
  ...["a, *b", "a=1, *b", "*a, **b"].map((parameters) => ({
    name: `The unclosed parameter list "${parameters}" preserves both neighbors`,
    statement: `def f(${parameters}): pass`,
    at: [1, 6 + parameters.length],
    remove: "): pass",
    kept: both,
  })),
  ...[
    { depth: 5, start: "fn(a=", end: ")" },
    { depth: 5, start: "a if b else fn(", end: ")" },
    { depth: 5, start: "lambda a: fn(", end: ")" },
    { depth: 6, start: "{a: ", end: "}" },
    { depth: 6, start: "[a, ", end: "]" },
    { depth: 2, start: "[a for b in fn(", end: ")]" },
  ].map(({ depth, start, end }) => ({
    name: `Code that ends in "${start}" at depth ${depth} preserves the preceding assignment`,
    statement: `${start.repeat(depth)}c${end.repeat(depth)}`,
    at: [1, start.length * depth],
    remove: `c${end.repeat(depth)}`,
    kept: [before],
  })),
  ...[
    { place: "a list argument", start: "fn(a, [b, c", end: "])" },
    { place: "a keyword argument's call", start: "fn(a=g(b", end: "))" },
    { place: "a lambda body's call", start: "fn(lambda c: g(c", end: "))" },
    {
      place: "a conditional alternative's call",
      start: "x = a if b else fn(c",
      end: ")",
    },
    {
      place: "a dictionary value's call",
      start: "x = {'a': fn(b",
      end: ")}",
    },
    {
      place: "a comprehension iterable's call",
      start: "[c for c in g(d",
      end: ")]",
    },
    {
      place: "an annotated assignment's call",
      start: "x: int = [g(a",
      end: ")]",
    },
    {
      place: "a first parameter's annotation",
      start: "def g(a: int",
      end: "): pass",
    },
    {
      place: "a second parameter's annotation",
      start: "def g(a, b: int",
      end: "): pass",
    },
  ].map(({ place, start, end }) => ({
    name: `Code that ends in ${place} deep in a method preserves both neighbors of the class`,
    statement: `class C:\n    def m(self):\n        if a:\n            b = 1\n            ${start}${end}`,
    at: [5, 12 + start.length],
    remove: end,
    kept: both,
  })),
];

const endings = [
  {
    name: "A call without arguments that ends the file under three blocks preserves the preceding assignment",
    statement:
      "if a:\n    b = 1\n    c = 2\n    for d in e:\n        f = 3\n        g = 4\n        while h:\n            i = 5\n            fn(j)",
    at: [9, 15],
    remove: "j)",
  },
  {
    name: "A top-level try body that ends the file in an unclosed call preserves the assignment before it",
    statement: "try:\n    a = 1\n    fn(b)\nfinally: pass",
    at: [3, 7],
    remove: "b)\nfinally: pass",
  },
  {
    name: "A try body that ends the file in an unclosed call preserves the assignment before the function",
    statement:
      "def f():\n    try:\n        a = 1\n        fn(b)\n    finally: pass",
    at: [4, 11],
    remove: "b)\n    finally: pass",
  },
  ...[
    { ending: "an operator", start: "c = a +", end: " d" },
    { ending: "an unclosed call", start: "fn(a", end: ")" },
    { ending: "an unclosed string", start: "c = 'a", end: "'" },
    { ending: "an unclosed triple quote", start: 'c = """a', end: '"""' },
    { ending: "a block header", start: "if a:", end: " pass" },
    { ending: "a try body", start: "try: a", end: "\n        finally: b" },
    { ending: "a decorator", start: "@a", end: "\n        def g(): b" },
  ].flatMap(({ ending, start, end }) =>
    [
      { close: "no newline", blank: "" },
      { close: "a newline", blank: "\n" },
      { close: "an indented blank line", blank: "\n        " },
    ].map(({ close, blank }) => {
      const text = `class C:\n    def f(self):\n        b = 1\n        ${start}`;
      return {
        name: `A file that ends in ${ending} and ${close} leaves its class whole`,
        statement: text + end,
        at: [4, 8 + start.length],
        remove: `${end}\n`,
        insert: blank,
        nodes: [["class_definition", text + blank]],
      };
    }),
  ),
  ...["a, b", "a, b, c,", "a: b"].map((parameters) => ({
    name: `The parameter list "${parameters}" that ends the file preserves the preceding assignment`,
    statement: `def f(${parameters}): pass`,
    at: [1, 6 + parameters.length],
    remove: "): pass",
  })),
];

const damages = [
  ...cases.map(({ statement, ...damage }) => ({
    ...damage,
    source: [before, statement, after, ""].join("\n"),
  })),
  ...endings.map(({ statement, ...damage }) => ({
    insert: "",
    nodes: [],
    ...damage,
    source: [before, statement, ""].join("\n"),
    kept: [before],
  })),
];

function offsetAt(source, row, column) {
  const lines = source.split("\n").slice(0, row);
  return lines.reduce((offset, line) => offset + line.length + 1, column);
}

function rangeOf(source, text) {
  const start = source.indexOf(text);
  assert.notEqual(start, -1, text);
  return [start, start + text.length]
    .map((offset) => {
      const lines = source.slice(0, offset).split("\n");
      return `[${lines.length - 1}, ${lines.at(-1).length}]`;
    })
    .join(" - ");
}

function assertRetained(result, source, kept, nodes) {
  assert.ifError(result.error);
  assert.equal(result.status, 1, result.stderr || source);
  const [tree] = result.stdout.trim().split(/\r?\nstdin\b/);
  const [root, ...children] = tree.split(/\r?\n {2}(?=\()/);
  assert.match(root, /^\(file /, source);
  for (const text of kept) {
    const start = `(assignment ${rangeOf(source, text)}`;
    const child = children.find((child) => child.startsWith(start));
    assert.ok(child, `Missing top-level ${text} in:\n${source}`);
    assert.doesNotMatch(child, /\((?:ERROR|MISSING)\b/, source);
  }
  for (const [type, text] of nodes)
    assert.ok(
      tree.includes(`(${type} ${rangeOf(source, text)}`),
      `Missing ${type} ${JSON.stringify(text)} in:\n${tree}`,
    );
}

test("The CLI limits the effect of damage in fresh and incremental parses", async (t) => {
  using runner = createTreeSitter();
  const library = buildParser(runner);
  const args = ["parse", "--lib-path", library, "--lang-name", "python"];
  for (const {
    name,
    source,
    at: [row, column],
    remove = "",
    insert = "",
    kept,
    nodes = [],
  } of damages)
    await t.test(name, () => {
      const start = offsetAt(source, row, column);
      const damaged =
        source.slice(0, start) + insert + source.slice(start + remove.length);
      const fresh = runner.run(args, { input: damaged });
      assertRetained(fresh, damaged, kept, nodes);
      // argv cannot contain NUL.
      if (insert === "\0") return;
      const edit = `${start} ${remove.length} ${insert}`;
      const edited = runner.run([...args, "--edits", edit], { input: source });
      assertRetained(edited, damaged, kept, nodes);
    });
});

test("Damaged sources parse alike each time and their repair restores the original tree", () => {
  for (const {
    source,
    at: [row, column],
    remove = "",
    insert = "",
  } of damages) {
    const parser = createParser();
    let tree = parser.parse(source);
    assert.equal(tree.rootNode.hasError, false, source);
    const original = snapshot(tree.rootNode);
    const damaged = editSource(tree, source, row, column, remove, insert);
    tree = parser.parse(damaged, tree);
    assert.equal(tree.rootNode.hasError, true, damaged);
    const [first, second] = [parser, createParser()].map((each) =>
      snapshot(each.parse(damaged).rootNode),
    );
    assert.deepEqual(first, second, damaged);
    const restored = editSource(tree, damaged, row, column, insert, remove);
    assert.equal(restored, source);
    assert.deepEqual(
      snapshot(parser.parse(restored, tree).rootNode),
      original,
      source,
    );
  }
});
