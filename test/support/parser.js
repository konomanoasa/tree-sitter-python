import python from "@konomanoasa/tree-sitter-python";
import Parser from "tree-sitter";

export function createParser() {
  const parser = new Parser();
  parser.setLanguage(python);
  return parser;
}
