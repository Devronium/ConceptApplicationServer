# Concept language grammar (EBNF)

This is the grammar of the Concept language as accepted by `conceptc`, taken from its lexer and
parser. Notation: `::=` definition, `|` alternative, `( )` grouping, `[ x ]` optional,
`{ x }` zero or more, `"x"` a literal token, `/* ... */` a comment. Names in `UPPER_CASE` are
lexical tokens, names in `lower_case` are grammar rules.

## 1. Lexical structure

```
program text      ::= { WHITESPACE | COMMENT | token }
WHITESPACE        ::= " " | TAB | CR | LF
COMMENT           ::= "//" { any char except LF }              /* line comment */
                    | "/*" { any char } "*/"                   /* block comment, no nesting */
                    | "#" { any char except LF }               /* only when # is the first non-blank
                                                                  character of the line (#!/usr/bin/...) */

token             ::= ID | NUMBER | STRING | REGEX | OPERATOR

ID                ::= ID_START { ID_CHAR }
                    | "@" ID_START { ID_CHAR }                 /* @line @filename @path @class @member @time */
ID_START          ::= LETTER | "_" | any byte >= 128
ID_CHAR           ::= ID_START | DIGIT

NUMBER            ::= DECIMAL | "0" ("x" | "X") HEXDIGIT { HEXDIGIT }
DECIMAL           ::= DIGIT { DIGIT } [ "." { DIGIT } ] [ ("e" | "E") [ "+" | "-" ] DIGIT { DIGIT } ]
                    /* (C strtod syntax; there are no unary signs inside a number, "-" is an operator) */

STRING            ::= '"' { DQ_CHAR | ESCAPE | INTERP } '"'
                    | "'" { SQ_CHAR | ESCAPE } "'"             /* no interpolation in '...' */
DQ_CHAR           ::= any char except '"' and "\" and the start of an INTERP
SQ_CHAR           ::= any char except "'" and "\"
ESCAPE            ::= "\" ( "n" | "t" | "r" | "a" | "b" | "f" | "v"
                          | "x" HEXDIGIT [ HEXDIGIT ]
                          | OCTDIGIT [ OCTDIGIT [ OCTDIGIT ] ]
                          | any other char )                   /* \" \' \\ \$ ... stand for the char */
INTERP            ::= "${" expression "}"                      /* braces nest */
                    | "$" ID                                   /* $name */
                      /* strings may span several lines; the text between interpolations is literal */

REGEX             ::= "/" { REGEX_CHAR | "\" any char } "/" { "i" | "m" | "g" }
                      /* only where an operand may start (after an operator, "(", ",", "return", ...
                         not after an identifier, number, string, ")" or "]"); one line */

OPERATOR          ::= "<<=" | ">>="
                    | "=>" | "=&" | "==" | "!=" | "<=" | ">=" | "&&" | "||" | "??" | "++" | "--"
                    | "+=" | "-=" | "*=" | "/=" | "%=" | "&=" | "^=" | "|=" | "<<" | ">>" | "->" | "::"
                    | "+" | "-" | "*" | "/" | "%" | "<" | ">" | "=" | "!" | "~" | "&" | "|" | "^"
                    | "?" | ":" | ";" | "," | "." | "(" | ")" | "[" | "]" | "{" | "}"
                      /* longest match first */
```

Keywords are ordinary `ID`s with a meaning only where the grammar uses them, so most can still be
used as names:
`class extends define include import pragma var function operator property get set override
public private protected static async if else while do for return break continue echo throw try
catch switch case default new value typeof classof length delete await super this`.

## 2. Program structure

```
program           ::= { top_item }

top_item          ::= class_decl
                    | define_decl
                    | include_decl
                    | import_decl
                    | pragma_line

define_decl       ::= "define" ID { token_on_same_line }       /* a text macro: the rest of the line is
                                                                  the body (may be empty, or "//" to
                                                                  comment out the rest of the line
                                                                  wherever the macro is used) */
include_decl      ::= "include" file_name [ ";" ]              /* file_name: a dotted name, a path or a
                                                                  string, all on one line */
import_decl       ::= "import" dotted_name                     /* a binary module, loaded at startup */
dotted_name       ::= ID { "." ID }
pragma_line       ::= "pragma" ID { token_on_same_line }       /* pragma used | warnings on|off |
                                                                  exceptions | implicit | strict;
                                                                  must start its line, no ";" */
```

## 3. Classes

```
class_decl        ::= "class" ID { "extends" ID } "{" { member } "}"

member            ::= ";"                                      /* empty member */
                    | pragma_line
                    | modifier                                 /* may precede any member */
                    | field_decl
                    | method_decl
                    | operator_decl
                    | property_decl
                    | override_decl

modifier          ::= "public" | "private" | "protected" | "override" | "function" | "async"
                    | "static"                                 /* "static" applies to the next method */

field_decl        ::= "var" [ "[" "]" ] field_item { "," field_item } ";"
field_item        ::= ID [ "=" assignment ]                    /* "var [] a" initializes a to [] */

method_decl       ::= ID "(" [ parameters ] ")" ( block | ";" ) /* ";" is an empty function;
                                                                   a method named like the class
                                                                   is the constructor */
operator_decl     ::= "operator" overloadable "(" [ parameters ] ")" block
overloadable      ::= "=" | "+=" | "-=" | "*=" | "/=" | "%=" | "&=" | "^=" | "|=" | "<<=" | ">>="
                    | "[" "]" | "!" | "~" | "++" | "--"
                    | "+" | "-" | "*" | "/" | "%" | "<<" | ">>" | "<" | "<=" | ">" | ">=" | "==" | "!="
                    | "&" | "^" | "|" | "&&" | "||"

property_decl     ::= "property" ID "{" { accessor } "}" [ ";" ]
accessor          ::= ( "get" | "set" ) ID ( "," | ";" )       /* ID: a member or method; the separator
                                                                  after the last accessor is optional */
override_decl     ::= "override" ID ";"                        /* removes the inherited member ID */

parameters        ::= parameter { "," parameter }
parameter         ::= [ "var" ] [ type_name ] ID [ "=" assignment ]
                      /* "var": by reference. Two words are "type name", one word is just the name:
                         foo(number n, string s, array a, delegate d, object o, Animal x, y) */
type_name         ::= "number" | "string" | "array" | "delegate" | "object" | ID   /* ID: a class name */
```

Semantic notes: `ID` before `(` in a class body is the method name (the word `function` is optional);
`extends` may be repeated (`extends A extends B`, multiple inheritance); a method defined twice in one
class is an error.

## 4. Statements

```
statement         ::= block
                    | ";"
                    | pragma_line
                    | var_stmt
                    | if_stmt | while_stmt | do_stmt | for_stmt | switch_stmt
                    | try_stmt
                    | "return" [ expression ] ";"
                    | "break" ";"
                    | "continue" ";"
                    | "echo" assignment ";"
                    | "throw" expression ";"
                    | expression ";"

block             ::= "{" { statement } "}"

var_stmt          ::= var_decl ";"
var_decl          ::= "var" [ "[" "]" ] var_item { "," var_item }
var_item          ::= ID [ ( "=" | "=&" ) assignment ]         /* "=&" assigns without operator= */

if_stmt           ::= "if" "(" expression ")" statement [ "else" statement ]
while_stmt        ::= "while" "(" expression ")" statement
do_stmt           ::= "do" statement "while" "(" expression ")" [ ";" ]
for_stmt          ::= "for" "(" [ var_decl | expression ] ";" [ expression ] ";" [ expression ] ")" statement
switch_stmt       ::= "switch" "(" expression ")" "{" { case_clause } "}"
case_clause       ::= ( "case" assignment | "default" ) ":" { statement }
try_stmt          ::= "try" statement "catch" "(" [ "var" ] ID ")" statement
```

## 5. Expressions

Precedence, from loosest to tightest:

```
expression        ::= assignment { "," assignment }            /* comma operator */

assignment        ::= conditional
                    | binary [ assign_op assignment ]          /* right associative */
conditional       ::= binary [ "?" assignment ":" assignment ]
                      /* the last part runs to the end of the expression, so it may be an assignment
                         or another ?: ; the result of ?: cannot be assigned to */
assign_op         ::= "=" | "=&" | "+=" | "-=" | "*=" | "/=" | "%=" | "&=" | "^=" | "|=" | "<<=" | ">>="
                      /* the left side must be: a name, a member (a.b, A::b), an index a[i],
                         or a call f(x) (an object with operator= / operator+= ... is assigned) */

binary            ::= unary { binop unary }                    /* by precedence, all left associative: */
                      /*  1  ??                                */
                      /*  2  ||                                */
                      /*  3  &&                                */
                      /*  4  |                                 */
                      /*  5  ^                                 */
                      /*  6  &                                 */
                      /*  7  ==  !=                            */
                      /*  8  <  <=  >  >=                      */
                      /*  9  <<  >>                            */
                      /* 10  +  -                              */
                      /* 11  *  /  %                           */
binop             ::= "??" | "||" | "&&" | "|" | "^" | "&" | "==" | "!=" | "<" | "<=" | ">" | ">="
                    | "<<" | ">>" | "+" | "-" | "*" | "/" | "%"

unary             ::= ( "!" | "-" | "+" | "~" | "++" | "--" ) unary
                    | word_op unary
                    | postfix
word_op           ::= "value" | "typeof" | "classof" | "length" | "delete" | "await"
                      /* a word_op is an operator only when an operand follows; when followed by
                         "=", ".", ";", ")", ",", "?" or ":" it is an ordinary name */

postfix           ::= primary { "." ID | "->" ID | "::" ID | "[" expression "]"
                              | "(" [ arguments ] ")" | "++" | "--" }
                      /* "::" must follow a class name: Class::member */
arguments         ::= assignment { "," assignment }

primary           ::= NUMBER
                    | STRING
                    | REGEX                                    /* /re/flags is new RegExp("re", flags) */
                    | ID                                       /* variable, class, this, super */
                    | "@" ID                                   /* compile-time constant */
                    | "var" ID                                 /* declaration inside an expression */
                    | "(" expression ")"                       /* a parenthesized assignment is "intended":
                                                                  no warning for (a = b) */
                    | array_literal
                    | "new" array_literal                      /* "new [1, 2]" is the same as "[1, 2]" */
                    | "new" ID [ "(" [ arguments ] ")" ]
                    | anonymous_function
                    | "async" anonymous_function

array_literal     ::= "[" [ element { "," element } [ "," ] ] "]"
element           ::= assignment [ ( "=>" | ":" ) assignment ]  /* key => value, or just a value */

anonymous_function::= "function" "(" [ parameters ] ")" block   /* only inside a class; value is a
                                                                   delegate bound to this */
```

Notes on the expression grammar:

* In `c ? a : b` the condition is the whole `binary` before the `?` (so `a ?? b ? x : y` tests `a ?? b`), and only the
  chosen side is evaluated. `[c ? 1 : 2 : v]` is a key and a value.
* `a.b`, `a->b` and `A::b` are the member access forms; `.` and `->` are interchangeable.
* `super(...)` calls the constructor of the first parent class.
* A call argument may be the special word `LOG_THIS`, which stands for two arguments, the file name
  and the line.
* `echo` takes exactly one operand: `echo a;` is correct, `echo;` and `echo a, b;` are not. Join values with `+`: `echo a + " " + b;`.

## 6. Text macros (`define`)

`define` is processed on the token stream before parsing, not by the grammar above:

```
define NAME body          every later NAME token is replaced by the body tokens
define NAME               an empty body (the name disappears)
define NAME //            using NAME comments out the rest of that line
```

A name declared as a member, local variable or parameter inside a class is not expanded in that
class. A `define` that is repeated with a different value gives warning 10009.

## 7. Operator members

The operators of section 3 are stored as methods named `__op_<MNEMONIC>`:
`= ASG`, `+= ASU`, `-= ADI`, `*= AMU`, `/= ADV`, `%= ARE`, `&= AAN`, `^= AXO`, `|= AOR`, `<<= ASL`,
`>>= ASR`, `[] IDX`, `! NOT`, `~ COM`, `++ INC`, `-- DEC`, `+ SUM`, `- DIF`, `* MUL`, `/ DIV`, `% REM`,
`<< SHL`, `>> SHR`, `< LES`, `<= LEQ`, `> GRE`, `>= GEQ`, `== EQU`, `!= NEQ`, `& AND`, `^ XOR`,
`| OR`, `&& BAN`, `|| BOR`.
