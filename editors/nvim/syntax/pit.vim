" Vim syntax file
" Language:     Pit
" Maintainer:   Cherry project
"
" Regex highlighting mirroring the Pit lexer in src/pit/lex/lexer.cpp and
" the keyword table in src/pit/lex/token_type.hpp. Lexical only: it does
" not try to resolve names, types, or validity.

if version < 600
  syntax clear
elseif exists("b:current_syntax")
  finish
endif

let s:cpo_save = &cpoptions
set cpoptions&vim

" Operators and punctuation (defined first so that later comment/string
" regions win at a shared start position, e.g. "/" vs. "/*").
syn match pitOperator            /[+\-*\/%<>=!&|?]/
syn match pitOperator            /&&\|||\|??\|==\|!=\|<=\|+=\|-=\|\*=\|\/=\|%=/
syn match pitDelimiter           /[()\[\]{};:,]/

" Keywords, from keyword_table in token_type.hpp. "none"/"true"/"false"
" are literal tokens there, so they live with the literals below.
syn keyword pitKeyword           fn extern return break continue
syn keyword pitKeyword           as try defer errdefer public private type
syn keyword pitConditional       if else
syn keyword pitRepeat            while for
syn keyword pitStorageClass      const let static struct impl

" Builtin types (sema_context's builtin table). "error" is both the
" kw_error keyword and the builtin error_value type; it is highlighted
" as a type so both readings get a sensible group.
syn keyword pitType              void bool i8 i16 i32 i64 i128 isize
syn keyword pitType              u8 u16 u32 u64 u128 usize f32 f64 error

" Literals.
syn keyword pitBoolean           true false none

" Numbers, mirroring _lex_number: decimal and 0x/0X hex runs with single
" "_" separators, fraction and exponent parts, leading-dot floats, and an
" optional trailing f/F float suffix (the only suffix; 1f is a float).
syn match pitNumber              "\<[0-9][0-9_]*\>"
syn match pitHexNumber           "\<0[xX][0-9a-fA-F][0-9a-fA-F_]*\>"
syn match pitFloat               /\%(\<[0-9][0-9_]*\.[0-9][0-9_]*\|\.[0-9][0-9_]*\)\%([eE][+-]\?[0-9][0-9_]*\)\?[fF]\?\>/
syn match pitFloat               "\<[0-9][0-9_]*\%([eE][+-]\?[0-9][0-9_]*[fF]\?\|[fF]\)\>"

" Escapes accepted by the lexer: \n \t \r \0 \\ \' \"
syn match pitEscape              contained "\\[ntr0\\'\\\"]"

syn region pitString             start=/"/ end=/"/ skip=/\\./ oneline contains=pitEscape
syn region pitChar               start=/'/ end=/'/ skip=/\\./ oneline contains=pitEscape

" Directives. Only @import and @size_of are specialized lexer tokens; any
" other @word lexes as a generic directive the parser rejects.
syn match pitDirective           "@\h\w*"
syn match pitBuiltinDirective    "@\<\(import\|size_of\)\>"

" Function calls.
syn match pitFunction            "\h\w*\ze\s*("

" Comments. Block comments nest in the Pit lexer, hence the recursive
" contains. /// line comments and /** ... */ block comments are doc
" comments. Defined last so they win over the "/" operator above.
syn match pitComment             /\/\/.*$/
syn match pitDocComment          /\/\/\/.*$/
syn region pitBlockComment       start=/\/\*/ end=/\*\// fold contains=pitBlockComment
syn region pitDocComment         start=/\/\*\*/ end=/\*\// fold contains=pitDocComment

" Default highlighting (standard group names, as in builtin syntax files).
hi def link pitComment           Comment
hi def link pitBlockComment      Comment
hi def link pitDocComment        Comment
hi def link pitKeyword           Keyword
hi def link pitConditional       Conditional
hi def link pitRepeat            Repeat
hi def link pitStorageClass      StorageClass
hi def link pitType              Type
hi def link pitBoolean           Boolean
hi def link pitNumber            Number
hi def link pitHexNumber         Number
hi def link pitFloat             Float
hi def link pitString            String
hi def link pitChar              Character
hi def link pitEscape            SpecialChar
hi def link pitDirective         Directive
hi def link pitBuiltinDirective  Directive
hi def link pitFunction          Function
hi def link pitOperator          Operator
hi def link pitDelimiter         Delimiter

let b:current_syntax = "pit"

let &cpoptions = s:cpo_save
unlet s:cpo_save
