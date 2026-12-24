(identifier) @variable

[
  (comment_marker)
  (comment_content)
] @comment

[
  (string_prefix)
  (string_content)
  (format_text)
] @string

[
  (escape_sequence
    !digits)
  (escape_digits)
  (escaped_brace)
  (unicode_name)
  "\\"
  "\\N"
  "\\U"
  "\\u"
  "\\x"
] @string.escape

[
  "True"
  "False"
] @boolean

(none) @constant.builtin

[
  (binary_digits)
  (octal_digits)
  (decimal_digits)
  (hex_digits)
  "0b"
  "0B"
  "0o"
  "0O"
  "0x"
  "0X"
  "e"
  "E"
  "j"
  "J"
] @number

(conversion_name) @character.special

[
  "as"
  "assert"
  "del"
  "else"
  "from"
  "global"
  "in"
  "nonlocal"
  "with"
  (break_statement)
  (continue_statement)
  (pass_statement)
] @keyword

[
  "if"
  "elif"
  "match"
  "case"
] @keyword.conditional

[
  "for"
  "while"
] @keyword.repeat

[
  "def"
  "lambda"
] @keyword.function

[
  "class"
  "type"
] @keyword.type

[
  "return"
  "yield"
] @keyword.return

[
  "async"
  "await"
] @keyword.coroutine

[
  "try"
  "except"
  "raise"
  "finally"
] @keyword.exception

"import" @keyword.import

"lazy" @keyword.modifier

[
  "and"
  "or"
  "not"
  "is"
] @keyword.operator

[
  "//"
  "%"
  "&"
  "|"
  "^"
  "~"
  "<<"
  ">>"
  "<"
  ">"
  "<="
  ">="
  "=="
  "!="
  "<>"
  ":="
  "+="
  "-="
  "*="
  "**="
  "/="
  "//="
  "%="
  "@="
  "&="
  "|="
  "^="
  "<<="
  ">>="
  "->"
] @operator

[
  "("
  ")"
  "["
  "]"
] @punctuation.bracket

[
  (string_open)
  (string_close)
  ","
  ":"
  ";"
] @punctuation.delimiter

[
  (line_continuation)
  "!"
] @punctuation.special

(if_statement
  (else_clause
    "else" @keyword.conditional))

[
  (for_statement
    (else_clause
      "else" @keyword.repeat))
  (while_statement
    (else_clause
      "else" @keyword.repeat))
  (for_statement
    "in" @keyword.repeat)
  (for_clause
    "in" @keyword.repeat)
]

[
  (try_statement
    (else_clause
      "else" @keyword.exception))
  (except_clause
    "as" @keyword.exception)
  (except_group_clause
    [
      "*"
      "as"
    ] @keyword.exception)
  (raise_statement
    "from" @keyword.exception)
]

[
  (from_import_statement
    "from" @keyword.import)
  (from_import_item
    "as" @keyword.import)
  (import_item
    "as" @keyword.import)
]

(yield_expression
  "from" @keyword.return)

(conditional_expression
  [
    "if"
    "else"
  ] @keyword.conditional.ternary)

(comparison
  "in" @keyword.operator)

[
  (binary_expression
    [
      "+"
      "-"
      "*"
      "**"
      "/"
      "@"
    ] @operator)
  (unary_expression
    [
      "+"
      "-"
    ] @operator)
  (literal_pattern
    [
      "+"
      "-"
    ] @operator)
  (assignment
    "=" @operator)
  (annotated_assignment
    "=" @operator)
  (type_alias_statement
    "=" @operator)
]

[
  (dictionary
    [
      "{"
      "}"
    ] @punctuation.bracket)
  (dictionary_comprehension
    [
      "{"
      "}"
    ] @punctuation.bracket)
  (mapping_pattern
    [
      "{"
      "}"
    ] @punctuation.bracket)
  (set
    [
      "{"
      "}"
    ] @punctuation.bracket)
  (set_comprehension
    [
      "{"
      "}"
    ] @punctuation.bracket)
]

[
  (attribute
    "." @punctuation.delimiter)
  (dotted_name
    "." @punctuation.delimiter)
  (value_pattern
    "." @punctuation.delimiter)
  (relative_module
    "." @punctuation.delimiter)
  (parameters
    [
      "*"
      "/"
    ] @punctuation.delimiter)
  (lambda_parameters
    [
      "*"
      "/"
    ] @punctuation.delimiter)
  (default_parameter
    "=" @punctuation.delimiter)
  (type_parameter
    "=" @punctuation.delimiter)
  (keyword_pattern
    "=" @punctuation.delimiter)
  (keyword_argument
    "=" @punctuation.delimiter)
]

[
  (variadic_parameter
    "*" @punctuation.special)
  (variadic_keyword_parameter
    "**" @punctuation.special)
  (type_parameter
    [
      "*"
      "**"
    ] @punctuation.special)
  (starred_expression
    "*" @punctuation.special)
  (starred_target
    "*" @punctuation.special)
  (dictionary_unpacking
    "**" @punctuation.special)
  (star_pattern
    "*" @punctuation.special)
  (rest_pattern
    "**" @punctuation.special)
  (starred_argument
    "*" @punctuation.special)
  (mapping_argument
    "**" @punctuation.special)
  (replacement_field
    [
      "{"
      "}"
      "="
    ] @punctuation.special)
]

(ellipsis
  "..." @constant.builtin)

[
  (from_import_statement
    "*" @character.special)
  (wildcard_pattern
    "_" @character.special)
]

(decorator
  "@" @attribute)

(named_unicode_escape
  [
    "{"
    "}"
  ] @string.escape)

[
  (integer
    "_" @number)
  (imaginary
    [
      "."
      "_"
    ] @number)
  (imaginary
    (exponent_part
      [
        "+"
        "-"
        "_"
      ] @number))
]

(float
  [
    (decimal_digits)
    "."
    "_"
  ] @number.float)

(float
  (exponent_part
    [
      (decimal_digits)
      "e"
      "E"
      "+"
      "-"
      "_"
    ] @number.float))

(dotted_name
  (identifier) @module)

(attribute
  name: (identifier) @variable.member)

(keyword_pattern
  name: (identifier) @variable.member)

(call
  function: (identifier) @function.call)

(call
  function: (attribute
    name: (identifier) @function.method.call))

(function_definition
  name: (identifier) @function)

(class_definition
  body: (suite
    [
      (function_definition
        name: (identifier) @function.method)
      (decorated_definition
        definition: (function_definition
          name: (identifier) @function.method))
    ]))

(class_definition
  name: (identifier) @type.definition)

(type_alias_statement
  name: (identifier) @type.definition)

(type_parameter
  name: (identifier) @type.definition)

(class_pattern
  class: (identifier) @type)

(class_pattern
  class: (value_pattern
    (identifier) @type .))

(parameter
  name: (identifier) @variable.parameter)

(default_parameter
  name: (identifier) @variable.parameter)

(variadic_parameter
  name: (identifier) @variable.parameter)

(variadic_keyword_parameter
  name: (identifier) @variable.parameter)

(keyword_argument
  name: (identifier) @variable.parameter)
