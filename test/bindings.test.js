import assert from "node:assert/strict";
import { test } from "node:test";
import language from "@konomanoasa/tree-sitter-python";
import Parser from "tree-sitter";

test("Node.js parses an indented function and exposes its name and file metadata", () => {
  const parser = new Parser();
  parser.setLanguage(language);
  assert.equal(parser.getLanguage(), language);
  const source = "def sample():\n    return 1\n";
  const root = parser.parse(source).rootNode;
  assert.equal(root.type, "file");
  assert.equal(root.hasError, false);
  assert.equal(root.text, source);
  assert.ok(
    language.nodeTypeInfo.some((node) => node.named && node.type === "file"),
  );
  const query = new Parser.Query(language, language.HIGHLIGHTS_QUERY);
  assert.deepEqual(
    query
      .captures(root)
      .filter((capture) => capture.name === "function")
      .map((capture) => capture.node.text),
    ["sample"],
  );
});
