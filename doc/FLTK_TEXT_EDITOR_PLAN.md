# Native FLTK Text Editor for Mario

## Goal

Build Mario's own native GUI text editor in C++ with FLTK. The editor owns its
document model and renderer; it does not embed or depend on another editor.
The first useful release opens, edits, searches, and saves local text files,
including files much larger than available RAM. It provides syntax highlighting,
font configuration, word wrap, line numbers, and search/replace. Python scripts
can extend the editor through a documented plugin interface.

## Scope and Defaults

- Start with one window and one document. Add tabs only after the document
  model and save semantics are stable.
- Support UTF-8 text, LF and CRLF line endings, and preserve the original line
  ending style unless the user changes it. Detect likely binary files and ask
  before treating them as text; a hex editor is out of scope.
- Include basic editing, undo/redo, a modified-document indicator, open/save/save
  as, configurable font and size, optional wrapping, line numbers, and literal
  incremental search/replace. Defer regex search, LSP, terminal emulation,
  collaboration, and a plugin marketplace.
- Do not use `Fl_Text_Editor` as the document store or require a complete file
  copy in its buffer. Use a custom FLTK drawing/input widget over an editor
  model so viewport rendering can remain lazy.
- Keep application code and any C++ dependencies in `app/usr-cxx/`. Keep any
  C dependencies in `app/usr/`, even when called by the C++ application. Reuse
  the existing FLTK build and Mario window backend; stage runtime assets and
  the executable through `rd/copy_files.py`.

## Proposed Architecture

### Document and Large-File I/O

Put a `Document` interface between the UI and storage. Use 64-bit byte offsets
throughout, and expose operations such as reading a byte range, finding line
boundaries, applying edits, and streaming a snapshot to a save target. The
widget requests only visible lines and a small prefetch margin.

For an opened file, retain the original bytes as an immutable base and store
changes in an append-only edit buffer addressed by a piece table/tree. Keep
edits, undo history, and line metadata separate from rendered FLTK text. Use a
balanced tree with subtree byte/newline counts for edited pieces, plus a sparse,
lazily populated line checkpoint index for untouched source ranges. Bound
decoded-line, syntax, and viewport caches with LRU limits; never allocate one
object per byte or eagerly build an offset for every line.

Hide source access behind a `read_at` abstraction. The first implementation
should compare bounded `pread`-style reads with windowed `mmap`; select mmap
only if Mario's mapping behavior, 32-bit address-space limits, filesystem
support, and truncation/error behavior pass the feasibility tests. Never map a
large file as one contiguous range. Keep window sizes and cache budgets
configurable constants, and make closing a document release mappings and file
descriptors deterministically.

Open should read metadata and enough bytes for the initial viewport, not scan
the entire file synchronously. Full-file operations (line-index completion,
search, replace-all, and save) must run in bounded chunks and report progress
or cancellation. A very long logical line must not cause unbounded allocation
or freeze painting; wrapping and highlighting should process visible slices
incrementally.

Treat the opened source as a snapshot. Before replacing the original on save,
compare its identity, size, and available modification timestamp with the
values captured at open; warn and require an explicit overwrite if it changed.

Save through a same-directory temporary file, stream the document snapshot,
flush/close it, then replace the destination only if Mario's filesystem
semantics support a safe rename sequence. Preserve permissions where supported.
If atomic replacement cannot be guaranteed, document the weaker behavior and
retain/recover the original rather than silently truncating it on save failure.
Save As and new-file creation must also handle partial writes, disk-full errors,
and cancellation without marking the document clean prematurely.

### Rendering and Editing

Implement a custom FLTK widget that draws only visible rows: background,
gutter, line numbers, styled text runs, selection, caret, and search matches.
Measure glyphs with the configured FLTK font; cache line layout by document
revision, font, width, and wrap mode. In wrapped mode, line numbers appear once
per logical line, with continuation rows aligned to text. Keep horizontal
scrolling available when wrap is off. Test tabs, combining characters, wide
UTF-8 characters, invalid UTF-8, and lines wider than the viewport.

Use a small command/controller layer for keyboard shortcuts and menus. Editing
operations update the model, undo history, syntax invalidation, line index, and
viewport together. Search is literal and incremental initially; replacement
must preserve file encoding and line-ending behavior. Do not block FLTK's event
loop for full-document scans or saves. The feasibility milestone must establish
whether to use incremental timer work, a helper process, or another supported
mechanism for long-running work on Mario.

### Syntax Highlighting

Begin with small, incremental built-in lexers for plain text, C/C++, Python,
shell, and JSON. Lex from a stable checkpoint before the visible region and
stop once the outgoing lexer state stabilizes; invalidate only affected ranges
after edits. Treat unknown file types as plain text and make highlighting
disableable for huge or pathological lines.

Do not add a parser dependency to the initial milestone. If broader and more
accurate language support is needed, evaluate Tree-sitter or another parser
later; because its runtime/grammars are C dependencies, keep their sources,
builds, and installs under `app/usr/`. Pin revisions and checksums, and include
only the grammars that fit the target image and performance budget.

### Settings and Python Plugins

Persist editor preferences in a user config file: font family/size, wrap,
line-number visibility, tab width, and syntax mode. A missing, malformed, or
unwritable config falls back to safe defaults and must not prevent startup.

Run Python plugins out of process using the packaged `/usr/bin/python` runtime
(currently sourced from `app/usr/`). Define a versioned, line-oriented JSON
protocol over pipes with explicit request/response IDs, bounded message sizes,
timeouts, and cancellation. The host should expose a small API for registering
user-invoked commands, reading document ranges, querying selection, and
submitting revision-checked edits; plugins must not receive pointers into the
editor model. Keep the host-side codec limited to this schema, validate every
field and message size, and avoid adding a general-purpose dependency unless
the implementation demonstrates it is needed. Integrate pipe readiness with
FLTK without blocking the UI, and surface plugin errors in a console/status
panel.

Plugins are trusted code, not sandboxed code: a plugin can access files and
processes available to the user. Do not auto-run project plugins or add an
automatic installer. Start with explicitly enabled, user-invoked scripts from
the user's configuration directory. Verify Python launch, pipes, process
cleanup, and JSON availability before committing to this interface; any new C
library remains under `app/usr/`.

## Milestones and Exit Gates

### E0 — Platform and Large-File Feasibility

- Audit FLTK app registration, Mario's 64-bit file-offset support, `pread`,
  file-backed/windowed `mmap`, seek behavior, rename semantics, and available
  process/thread primitives. Confirm the application stays within the 32-bit
  address space and that long operations can yield without UI stalls.
- Build a small non-product prototype that opens a sparse file, reads ranges
  from its beginning/middle/end, handles a line crossing an I/O window, and
  saves a streamed copy. Compare bounded reads and windowed mappings under the
  same measurements; choose and document one backend before implementing the
  editor model.
- Initial qualification target: a 1 GiB sparse text file and a 1 MiB logical
  line. Opening and first paint must not require reading or mapping the whole
  file. Provisional budget: editor-controlled source, line-index, syntax, and
  layout caches stay at or below 64 MiB for an untouched file, with checkpoint
  eviction/rescan when needed. Record bytes read, peak editor-owned memory,
  first-paint time, and viewport responsiveness. The supported maximum and
  cache budget are finalized from these results, not inferred from the
  file-offset type alone.
- Validate UTF-8, CRLF, empty files, no final newline, invalid bytes, read-only
  files, truncated/replaced files, and disk-full/error behavior.

**Exit gate:** a short design note records verified syscall/filesystem behavior,
the selected I/O backend, cache/window limits, operation model, and measured
large-file results. If required primitives are absent, revise the design before
building on them.

### E1 — Document Model and Tests

- Implement the source abstraction, piece tree/table, sparse line checkpoints,
  line-ending metadata, edit operations, and bounded undo/redo.
- Add model-focused C++ tests under `app/test-cxx/` for random edits against a
  simple reference string, line/offset conversions, long lines, piece
  coalescing, undo/redo, and reads across source windows.
- Add streamed save tests for exact bytes, failure/cancellation, and preserving
  the original destination when the replacement path fails.

**Exit gate:** model tests pass and memory/latency measurements remain within
the E0 budgets for the qualification fixtures.

### E2 — FLTK Editor MVP

- Add the app under `app/usr-cxx/`, register it with the existing C++ build,
  reuse the Mario FLTK backend, and package it with `rd/copy_files.py`.
- Implement visible-row rendering, caret/selection, keyboard text input,
  scrolling, open/save/save as, dirty indicator, undo/redo, and basic menus.
- Add a GUI test that opens a human-readable file, edits and saves it under
  `/tmp`, and verifies both visible behavior and resulting file bytes.

**Exit gate:** the application launches from the desktop and command line,
handles close/save decisions, and remains responsive while opening and saving
the E0 large-file fixture.

### E3 — Navigation and Display Features

- Add line numbers, configurable font family/size, wrap toggle, tab width, and
  status information (line/column, encoding, modified state).
- Add literal incremental find, next/previous, replace, and cancellable
  replace-all. Keep byte offsets stable when searches cross I/O windows.
- Add position-independent GUI checks for line-number/wrap/font controls and
  serial/filesystem assertions for search and replacement results.

**Exit gate:** display changes do not corrupt the model, and search/replace
works on both small files and large files without freezing the window.

### E4 — Syntax Highlighting

- Add incremental built-in lexers for the initial language set, extension and
  shebang detection, plain-text fallback, and a preference to disable parsing.
- Add fixtures for multiline state, edits that alter following lexer state,
  long lines, UTF-8, and file-type overrides.

**Exit gate:** syntax work is bounded to affected/visible ranges and highlighting
can be disabled without changing editing behavior.

### E5 — Python Plugin API

- Implement the supervised helper protocol, version negotiation, command
  registration, document-range reads, revision-checked edits, cancellation,
  timeout/error reporting, and clean process teardown.
- Ship one small example plugin and protocol documentation. Test malformed or
  oversized messages, plugin exit, timeout, stale revisions, and user shutdown.

**Exit gate:** a user explicitly starts a sample plugin, invokes its command,
and observes a valid edit while the UI remains responsive. The UI clearly states
that plugins run with the user's privileges and are not sandboxed.

## Build, Packaging, and Validation

- Keep all C dependencies in `app/usr/` and all C++ dependencies in
  `app/usr-cxx/`; do not fetch dependencies during target builds. Avoid new
  dependencies until a measured requirement justifies one.
- Add unit/model tests to the existing C++ test discovery path. Add a focused
  guest GUI test under `tests/gui/`; wait for window readiness before input,
  prefer position-independent visual assertions, and isolate writable files
  under `/tmp`.
- For implementation changes under `app/` or `tests/`, run the code-check
  scanner, build affected targets, and rebuild `make disk-image-vbe_1024x768`
  before the GUI test. Use the repository's targeted GUI runner before broader
  suites.

## Decisions to Confirm During E0

- Whether windowed `mmap` works reliably across Mario filesystems or bounded
  `pread` should be the only initial backend.
- Whether the first release supports only UTF-8 or also offers explicit legacy
  encoding conversion; default plan is UTF-8 with invalid-byte preservation.
- Which filesystem replacement guarantees are available for safe save/rename.
- Whether asynchronous file work should use incremental event-loop slices or
  a helper process, based on supported primitives and responsiveness tests.
- Whether initial syntax highlighting stays with built-in lexers or later adds
  a pinned C parser runtime under `app/usr/`.
