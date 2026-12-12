import type {SidebarsConfig} from '@docusaurus/plugin-content-docs';

// Long-form reference pages are generated from ../README.md by
// scripts/sync-readme.mjs (content/generated/, gitignored); sidebar
// ids below must match the SECTIONS list there.
const sidebars: SidebarsConfig = {
  docsSidebar: [
    {
      type: 'category',
      label: 'Getting started',
      items: [
        'index',
        'getting-started/index',
        'getting-started/first-program',
        'generated/building-cherry',
      ],
    },
    {
      type: 'category',
      label: 'The Pit language',
      items: [
        'generated/language-whole-program',
        'generated/language-lexical-rules',
        'generated/language-literals',
        'generated/language-types',
        'generated/language-declarations',
        'generated/language-statements',
        'generated/language-expressions',
        'generated/language-typing-rules',
        'generated/language-tour',
        'generated/language-not-in-pit',
      ],
    },
    {
      type: 'category',
      label: 'Compiler',
      items: ['generated/compiler-pipeline'],
    },
    {
      type: 'category',
      label: 'Orchard build driver',
      items: ['generated/orchard-projects'],
    },
    {
      type: 'category',
      label: 'Standard library',
      items: ['generated/standard-library'],
    },
    {
      type: 'category',
      label: 'Editors and LSP',
      items: ['generated/editor-support'],
    },
    {
      type: 'category',
      label: 'Project',
      items: [
        'project/principles',
        'generated/status-and-known-limits',
        'project/contributing',
        'generated/license',
      ],
    },
  ],
};

export default sidebars;
