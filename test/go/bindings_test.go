package tree_sitter_python_test

import (
	"testing"

	grammar "github.com/konomanoasa/tree-sitter-python/bindings/go"
	sitter "github.com/tree-sitter/go-tree-sitter"
)

func TestParsesPythonFunctionWithIndentedBody(t *testing.T) {
	source := []byte("def sample():\n    return 1\n")
	language := sitter.NewLanguage(grammar.Language())
	parser := sitter.NewParser()
	defer parser.Close()
	if err := parser.SetLanguage(language); err != nil {
		t.Fatal(err)
	}
	tree := parser.Parse(source, nil)
	if tree == nil {
		t.Fatal("parser returned no tree")
	}
	defer tree.Close()
	root := tree.RootNode()
	if root.Kind() != "file" || root.HasError() || root.Utf8Text(source) != string(source) {
		t.Fatalf("expected a complete file, got %s", root.ToSexp())
	}
}
