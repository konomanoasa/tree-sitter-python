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
  (string_open)
  (string_close)
] @punctuation.delimiter

[
  (escape_sequence
    !digits)
  (escape_digits)
  (escaped_brace)
] @string.escape

(escape_sequence
  [
    "\\"
    "\\x"
    "\\u"
    "\\U"
  ] @string.escape)

[
  "True"
  "False"
] @boolean

(none) @constant.builtin

(ellipsis
  "..." @constant.builtin)

(wildcard_pattern
  "_" @character.special)

[
  "assert"
  "as"
  "del"
  "global"
  "nonlocal"
  "with"
  (break_statement)
  (continue_statement)
  (pass_statement)
] @keyword

[
  "if"
  "elif"
  "else"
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

[
  "from"
  "import"
] @keyword.import

"lazy" @keyword.modifier

[
  "and"
  "or"
  "not"
  "is"
  "in"
] @keyword.operator

[
  "+"
  "-"
  "*"
  "**"
  "/"
  "//"
  "%"
  "@"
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
  "="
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
  "{"
  "}"
] @punctuation.bracket

(named_unicode_escape
  _ @string.escape)

[
  "."
  ","
  ":"
  ";"
] @punctuation.delimiter

(from_import_statement
  "*" @character.special)

(except_group_clause
  "*" @keyword.exception)

(relative_module
  "..." @punctuation.delimiter)

[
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
]

[
  (for_statement
    "in" @keyword.repeat)
  (for_clause
    "in" @keyword.repeat)
]

(integer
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
    "_"
  ] @number)

(float
  [
    (decimal_digits)
    "."
    "_"
  ] @number.float)

(imaginary
  [
    (decimal_digits)
    "."
    "_"
    "j"
    "J"
  ] @number)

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

(imaginary
  (exponent_part
    [
      (decimal_digits)
      "e"
      "E"
      "+"
      "-"
      "_"
    ] @number))

(line_continuation) @punctuation.special

(conditional_expression
  [
    "if"
    "else"
  ] @keyword.conditional.ternary)

(raise_statement
  "from" @keyword.exception)

(yield_expression
  "from" @keyword.return)

(decorator
  "@" @attribute)

(replacement_field
  [
    "{"
    "}"
    "="
  ] @punctuation.special)

(conversion
  "!" @punctuation.special)

(conversion_name) @character.special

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
