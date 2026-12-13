# Fixture Corpus

These fixtures are meant to be consumed by future unit, integration, and golden tests.

- `large/plain/large_story.txt` is a large plain-text file with predictable anchors, long lines, tabs, and repeated search tokens.
- `large/code/large_sample.cpp` is a large C++ translation unit with comments, macros, strings, raw strings, templates, numbers, and repeated function bodies.
- `syntax/cpp_stress.cpp` is a smaller syntax-focused C++ file for token-category snapshots.
- `syntax/unified_diff.patch` is a patch fixture for diff-file syntax highlighting.
- `diff/simple/` contains a deterministic text pair with stable expected row and hunk counts.
- `diff/code/` contains a code-oriented compare pair for visual diff and syntax-in-compare tests.
- `diff/git/base/` and `diff/git/head/` are matching working trees intended for tests that create a temporary git repository and exercise file-history and compare flows.

`manifest.json` records the generated files, their sizes, and exact expectations for the deterministic diff pairs.
- `terminal/claude-code-2.1.294-trust-dialog.raw` is Claude Code 2.1.294's real first frame at 40x120 (its folder-trust dialog, the workspace path scrubbed to `/tmp/project`), recorded through a pty; it ends with the queries it sends at startup. Replayed by `TerminalSession/ReplaysClaudeCodeTrustDialog`.
- `markdown/every-construct.md` holds every construct the Markdown reading view names (front matter, headings, inline styles, links, lists, tasks, quotes, rules, code, tables, images, raw HTML, entities, math, footnotes); `MarkdownBlocks/EveryConstructFixtureLosesNoCharacter` parses it.
- `markdown/hover-runs.golden` is the hover renderer's output for the language-server fixtures, recorded before the reading view extended the inline pass; `MarkdownRuns/HoverOutputIsUnchanged` compares against it.
