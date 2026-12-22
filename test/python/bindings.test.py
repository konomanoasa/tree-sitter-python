import unittest
from importlib.resources import files
from types import CapsuleType

import tree_sitter_python as grammar

from tree_sitter import Language, Parser, Query, QueryCursor


class BindingsTest(unittest.TestCase):
    def test_indented_function_has_a_name_capture(self):
        capsule = grammar.language()
        self.assertIsInstance(capsule, CapsuleType)
        language = Language(capsule)
        self.assertEqual(language.name, "python")
        source = b"def sample():\n    return 1\n"
        root = Parser(language).parse(source).root_node
        self.assertEqual(root.type, "file")
        self.assertEqual(root.text, source)
        self.assertFalse(root.has_error)
        query = Query(language, grammar.HIGHLIGHTS_QUERY)
        names = QueryCursor(query).captures(root)["function"]
        self.assertEqual([node.text for node in names], [b"sample"])

    def test_package_contains_python_type_files(self):
        package = files(grammar)
        for filename in ("binding.pyi", "py.typed"):
            with self.subTest(filename=filename):
                self.assertTrue(package.joinpath(filename).is_file())


if __name__ == "__main__":
    unittest.main()
