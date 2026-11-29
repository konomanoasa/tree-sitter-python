import unittest
from importlib.resources import files
from types import CapsuleType

import tree_sitter_python

from tree_sitter import Language, Parser, Query, QueryCursor


class BindingsTest(unittest.TestCase):
    def test_indented_function_has_a_name_capture(self):
        capsule = tree_sitter_python.language()
        self.assertIsInstance(capsule, CapsuleType)
        language = Language(capsule)
        self.assertEqual(language.name, "python")
        source = b"def sample():\n    return 1\n"
        root = Parser(language).parse(source).root_node
        self.assertEqual(root.type, "file")
        self.assertEqual(root.text, source)
        self.assertFalse(root.has_error)
        package = files(tree_sitter_python)
        self.assertTrue(package.joinpath("binding.pyi").is_file())
        self.assertTrue(package.joinpath("py.typed").is_file())
        query = Query(language, tree_sitter_python.HIGHLIGHTS_QUERY)
        names = QueryCursor(query).captures(root)["function"]
        self.assertEqual([node.text for node in names], [b"sample"])


if __name__ == "__main__":
    unittest.main()
