// Generates long-form site pages from the repo-root README.md, which
// stays canonical (see ../AGENTS.md: prose documentation lives in the
// README and per-area READMEs). Runs on `prebuild`/`prestart`; output
// lands in content/generated/ (gitignored) and is rebuilt every time,
// so the hosted site cannot drift from the in-repo source.
//
// Each generated page is one README section (matched by exact heading
// text). Repo-relative Markdown links are rewritten to GitHub URLs so
// cross-references (AGENTS.md, editors/, LICENSE, ...) keep working
// from the hosted site.

import {mkdir, readFile, writeFile} from 'node:fs/promises';
import {dirname, join} from 'node:path';
import {fileURLToPath} from 'node:url';

const here = dirname(fileURLToPath(import.meta.url));
const repoRoot = join(here, '..', '..');
const outDir = join(here, '..', 'content', 'generated');
const GITHUB = 'https://github.com/WilliammGalvin/Cherry';

const SECTIONS = [
  // Concat of two README sections, in order.
  {
    id: 'building-cherry',
    title: 'Building Cherry',
    sidebarLabel: 'Building Cherry',
    headings: ['Requirements', 'Build and test'],
  },
  // Subsections of "## The Pit language".
  {id: 'language-whole-program', title: 'Programs', sidebarLabel: 'Programs', headings: ['A whole program, one module']},
  {id: 'language-lexical-rules', title: 'Lexical rules', headings: ['Lexical rules']},
  {id: 'language-literals', title: 'Literals', headings: ['Literals']},
  {id: 'language-types', title: 'Types', headings: ['Types']},
  {id: 'language-declarations', title: 'Declarations', headings: ['Declarations']},
  {id: 'language-statements', title: 'Statements', headings: ['Statements']},
  {id: 'language-expressions', title: 'Expressions and precedence', headings: ['Expressions and precedence']},
  {id: 'language-typing-rules', title: 'Typing rules', sidebarLabel: 'Typing rules that surprise', headings: ['Typing rules that surprise']},
  {id: 'language-tour', title: 'A longer example', sidebarLabel: 'Language tour', headings: ['A longer example']},
  {id: 'language-not-in-pit', title: 'What Pit does not have (yet)', sidebarLabel: 'Not in Pit (yet)', headings: ['What Pit does not have (yet)']},
  // Top-level README sections.
  {id: 'compiler-pipeline', title: 'Compiler pipeline', headings: ['Compiler pipeline']},
  {id: 'orchard-projects', title: 'Orchard projects', sidebarLabel: 'Manifests and commands', headings: ['Orchard projects']},
  {id: 'standard-library', title: 'Standard library', headings: ['Standard library']},
  {id: 'editor-support', title: 'Editor support', headings: ['Editor support']},
  {id: 'status-and-known-limits', title: 'Status and known limits', sidebarLabel: 'Status', headings: ['Status (v0.1.0)']},
  {id: 'license', title: 'License', headings: ['License']},
];

function sectionBody(lines, heading) {
  const start = lines.findIndex((l) => l.trim() === heading);
  if (start === -1) {
    throw new Error(`sync-readme: heading not found in README.md: ${heading}`);
  }
  const level = heading.startsWith('###') ? 3 : 2;
  let end = lines.length;
  for (let i = start + 1; i < lines.length; i++) {
    const m = lines[i].match(/^(#{1,6}) /);
    if (m && m[1].length <= level) {
      end = i;
      break;
    }
  }
  return lines.slice(start + 1, end).join('\n').trim() + '\n';
}

function rewriteLinks(markdown) {
  return markdown.replace(/\[([^\]]*)\]\(([^)\s]+)\)/g, (whole, text, target) => {
    if (/^(https?:|mailto:)/.test(target)) return whole;
    if (target.startsWith('#')) {
      return `[${text}](${GITHUB}/blob/develop/README.md${target})`;
    }
    if (target.startsWith('/')) return whole; // site-absolute, keep
    const clean = target.replace(/^\.\//, '');
    const blob = `${GITHUB}/blob/develop/${clean}`;
    const isDir = clean.endsWith('/') || !/\.[a-z0-9]+$/i.test(clean);
    return `[${text}](${isDir ? `${GITHUB}/tree/develop/${clean}` : blob})`;
  });
}

const readme = await readFile(join(repoRoot, 'README.md'), 'utf8');
const lines = readme.split('\n');

await mkdir(outDir, {recursive: true});
for (const section of SECTIONS) {
  const body = section.headings
    .map((h) => {
      const heading = lines.some((l) => l.trim() === `## ${h}`) ? `## ${h}` : `### ${h}`;
      return sectionBody(lines, heading);
    })
    .join('\n');
  const frontmatter = [
    '---',
    `id: ${section.id}`,
    `title: ${JSON.stringify(section.title)}`,
    `sidebar_label: ${JSON.stringify(section.sidebarLabel ?? section.title)}`,
    '---',
    '',
    '{/* Generated from ../README.md by scripts/sync-readme.mjs; edit the README, not this file. */}',
    '',
    '',
  ].join('\n');
  await writeFile(join(outDir, `${section.id}.md`), frontmatter + rewriteLinks(body));
}
console.log(`sync-readme: generated ${SECTIONS.length} pages into content/generated/`);
