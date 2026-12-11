// Tokenizes a sample Pit snippet with vscode-textmate and asserts the
// scopes the grammar is expected to produce. Run: npm run check-grammar
import { readFileSync } from 'node:fs';
import textmate from 'vscode-textmate';
import oniguruma from 'vscode-oniguruma';

const { Registry, INITIAL } = textmate;
const { loadWASM, createOnigScanner, createOnigString } = oniguruma;

const root = new URL('..', import.meta.url);
const wasm = readFileSync(
  new URL('node_modules/vscode-oniguruma/release/onig.wasm', root),
);
await loadWASM(wasm);

const registry = new Registry({
  onigLib: Promise.resolve({ createOnigScanner, createOnigString }),
  loadGrammar: async (scopeName) =>
    scopeName === 'source.pit'
      ? JSON.parse(
          readFileSync(new URL('syntaxes/pit.tmLanguage.json', root), 'utf8'),
        )
      : null,
});

const grammar = await registry.loadGrammar('source.pit');
if (!grammar) {
  console.error('FAIL: could not load source.pit grammar');
  process.exit(1);
}

const sample = [
  '/// Adds two integers.',
  '//// Not a doc comment.',
  '/** Block doc. */',
  '/*** Not a block doc. */',
  '@import core.math.{ min };',
  'fn add(a: i32, b: i32): i32 {',
  '  let s = "hello\\n";',
  "  let c = 'x';",
  '  if (a > 0x10) { return a + b; }',
  '  let f: f64 = 1.5e3;',
  '  return @size_of(i32);',
  '}',
].join('\n');

let state = INITIAL;
const lines = sample.split('\n').map((text) => {
  const result = grammar.tokenizeLine(text, state);
  state = result.ruleStack;
  return { text, tokens: result.tokens };
});

function scopesAt(lineText, needle) {
  const line = lines.find((entry) => entry.text.includes(lineText));
  if (!line) {
    throw new Error(`sample line not found: ${lineText}`);
  }
  const index = line.text.indexOf(needle);
  const token = line.tokens.find(
    (entry) => entry.startIndex <= index && index < entry.endIndex,
  );
  return token ? token.scopes : [];
}

const checks = [
  ['fn keyword', 'fn add(', 'fn', 'storage.type.function.pit'],
  ['fn name', 'fn add(', 'add', 'entity.name.function.pit'],
  ['/// doc comment', '/// Adds', 'Adds', 'comment.documentation.pit'],
  ['/** */ doc comment', '/** Block doc.', 'Block', 'comment.documentation.pit'],
  ['string literal', '"hello', 'hello', 'string.quoted.double.pit'],
  ['char literal', "'x'", "'x'", 'constant.character.pit'],
  ['builtin type i32', 'fn add(', 'i32', 'support.type.pit'],
  ['builtin type f64', 'f64 =', 'f64', 'support.type.pit'],
  ['hex number', '0x10', '0x10', 'constant.numeric.integer.hex.pit'],
  ['float number', '1.5e3', '1.5', 'constant.numeric.float.pit'],
  ['@import directive', '@import', '@import', 'keyword.directive.pit'],
  ['@size_of directive', '@size_of', '@size_of', 'keyword.directive.pit'],
];

let failures = 0;
for (const [label, lineText, needle, scope] of checks) {
  const scopes = scopesAt(lineText, needle);
  if (scopes.includes(scope)) {
    console.log(`PASS: ${label} -> ${scope}`);
  } else {
    failures += 1;
    console.log(`FAIL: ${label} expected ${scope}, got [${scopes.join(', ')}]`);
  }
}

// Negative checks: //// and /*** are plain comments, not documentation.
for (const [label, lineText, needle] of [
  ['//// is not a doc comment', '//// Not', 'Not'],
  ['/*** is not a doc comment', '/*** Not', 'Not'],
]) {
  const scopes = scopesAt(lineText, needle);
  if (!scopes.includes('comment.documentation.pit')) {
    console.log(`PASS: ${label} (scopes: ${scopes.join(', ')})`);
  } else {
    failures += 1;
    console.log(`FAIL: ${label} unexpectedly documentation-scoped`);
  }
}

if (failures > 0) {
  console.error(`check-grammar: ${failures} failure(s)`);
  process.exit(1);
}
console.log('check-grammar: all checks passed');
