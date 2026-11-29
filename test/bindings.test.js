import assert from "node:assert/strict";
import { test } from "node:test";
import python from "@konomanoasa/tree-sitter-python";
import Parser from "tree-sitter";

test("the Node.js binding parses an indented function and exposes its name and file metadata", () => {
  const source = "def sample():\n    return 1\n";
  const parser = new Parser();
  parser.setLanguage(python);
  const root = parser.parse(source).rootNode;
  assert.equal(root.type, "file");
  assert.equal(root.hasError, false);
  assert.equal(root.text, source);
  assert.ok(
    python.nodeTypeInfo.some((node) => node.named && node.type === "file"),
  );
  const query = new Parser.Query(python, python.HIGHLIGHTS_QUERY);
  assert.deepEqual(
    query
      .captures(root)
      .filter((capture) => capture.name === "function")
      .map((capture) => capture.node.text),
    ["sample"],
  );
});
