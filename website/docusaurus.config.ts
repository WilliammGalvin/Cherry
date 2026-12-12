import {themes as prismThemes} from 'prism-react-renderer';
import type {Config} from '@docusaurus/types';
import type * as Preset from '@docusaurus/preset-classic';

// Cherry's in-repo documentation convention (see ../AGENTS.md) is that
// prose lives in the root README.md and per-area READMEs, not in a
// top-level docs/ folder. The site follows that: long-form pages are
// generated from ../README.md by scripts/sync-readme.mjs into
// content/generated/ at build time (see `prebuild`/`prestart`), and
// hand-written pages live in content/. The docs plugin path below is
// therefore `content`, deliberately not `docs`.
const config: Config = {
  title: 'Cherry',
  tagline: 'A small compiled language, grown piece by piece.',
  // No favicon asset yet: Cherry's visual identity is undecided.

  future: {
    v4: true,
  },

  url: 'https://cherry.williamgalvin.me',
  baseUrl: '/',

  organizationName: 'WilliammGalvin',
  projectName: 'Cherry',

  trailingSlash: false,
  onBrokenLinks: 'throw',
  markdown: {
    hooks: {
      onBrokenMarkdownLinks: 'throw',
    },
  },

  i18n: {
    defaultLocale: 'en',
    locales: ['en'],
  },

  presets: [
    [
      'classic',
      {
        docs: {
          path: 'content',
          routeBasePath: '/',
          sidebarPath: './sidebars.ts',
          // Generated pages have no meaningful edit URL (their source is
          // ../README.md); hand-written pages are edited in this repo.
          editUrl: undefined,
        },
        blog: false,
        theme: {
          customCss: './src/css/custom.css',
        },
      } satisfies Preset.Options,
    ],
  ],

  themeConfig: {
    // No logo asset yet: Cherry's visual identity is undecided (see
    // ../AGENTS.md). Text wordmark only until it is settled.
    navbar: {
      title: 'Cherry',
      items: [
        {
          to: '/',
          position: 'left',
          label: 'Home',
        },
        {
          type: 'dropdown',
          label: 'Documentation',
          position: 'left',
          items: [
            {to: '/getting-started/', label: 'Getting started'},
            {to: '/generated/language-lexical-rules', label: 'The Pit language'},
            {to: '/generated/language-tour', label: 'Language tour'},
            {to: '/generated/compiler-pipeline', label: 'Compiler pipeline'},
            {to: '/generated/orchard-projects', label: 'Orchard build driver'},
            {to: '/generated/standard-library', label: 'Standard library'},
            {to: '/generated/editor-support', label: 'Editors and LSP'},
          ],
        },
        {
          href: 'https://github.com/WilliammGalvin/Cherry/tree/develop/examples',
          label: 'Examples',
          position: 'left',
        },
        {
          href: 'https://github.com/WilliammGalvin/Cherry',
          label: 'GitHub',
          position: 'right',
        },
      ],
    },
    footer: {
      style: 'dark',
      links: [
        {
          title: 'Documentation',
          items: [
            {
              label: 'Introduction',
              to: '/',
            },
            {
              label: 'Getting started',
              to: '/getting-started/',
            },
            {
              label: 'The Pit language',
              to: '/generated/language-lexical-rules',
            },
            {
              label: 'Language tour',
              to: '/generated/language-tour',
            },
          ],
        },
        {
          title: 'Build',
          items: [
            {
              label: 'Compiler pipeline',
              to: '/generated/compiler-pipeline',
            },
            {
              label: 'Orchard projects',
              to: '/generated/orchard-projects',
            },
            {
              label: 'Standard library',
              to: '/generated/standard-library',
            },
            {
              label: 'Editors and LSP',
              to: '/generated/editor-support',
            },
          ],
        },
        {
          title: 'Project',
          items: [
            {
              label: 'Source code',
              href: 'https://github.com/WilliammGalvin/Cherry',
            },
            {
              label: 'Changelog',
              href: 'https://github.com/WilliammGalvin/Cherry/blob/develop/CHANGELOG.md',
            },
            {
              label: 'Status and known limits',
              to: '/generated/status-and-known-limits',
            },
            {
              label: 'Examples',
              href: 'https://github.com/WilliammGalvin/Cherry/tree/develop/examples',
            },
          ],
        },
        {
          title: 'Ecosystem',
          items: [
            {
              label: 'dot.orchard',
              href: 'https://dotorchard.williamgalvin.me',
            },
            {
              label: 'petal',
              href: 'https://petal.williamgalvin.me',
            },
          ],
        },
      ],
      copyright: `Copyright © ${new Date().getFullYear()} William Galvin. Cherry is GPL-3.0-only; the Pit standard library is MPL-2.0. Built with Docusaurus.`,
    },
    prism: {
      theme: prismThemes.github,
      darkTheme: prismThemes.dracula,
      additionalLanguages: ['rust', 'diff'],
    },
  } satisfies Preset.ThemeConfig,
};

export default config;
