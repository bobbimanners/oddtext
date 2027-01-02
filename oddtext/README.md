# Oddtext

**A native OpenDocument word processor for the terminal.**

Oddtext is a small, fast, keyboard-first word processor for writing everything
from ordinary correspondence to technical reports and book manuscripts. It
edits OpenDocument Text (`.odt`) directly, rather than translating documents
into a private file format. It also reads and writes UTF-8 plain text.

**View > Text editor view** removes the page-width limit and soft-wraps
text across the available terminal columns. It defaults to on for plain text
and off for ODT. Toggle it at any time without altering document styles,
line breaks or file format.

- Named styles, rich text, lists, tables, pictures, notes and page-numbered contents.
- Reveal Codes, an editable ODT structure tree and formatting diagnostics.
- Hierarchical document navigation, folding and whole-section editing.
- Undo/redo, crash recovery, spellcheck and a shared clipboard between instances.
- Native proportional-font PostScript typesetting, print preview, PDF, HTML and Markdown export.

## A little manifesto

Your documents belong to you. You should be able to understand their structure,
see where their formatting comes from and repair it when necessary. Inspired by
WordPerfect's Reveal Codes, Oddtext makes the machinery visible rather than
hiding it behind a simulation of a printed page. It favours clean, maintainable
ODT documents and conservatively preserves structures it cannot safely edit.
It is not trying to replicate every feature of a graphical office suite.

*Won't be big and professional like GNU.*

## Where does it run?

Linux, from a 32-bit 486 running Slackware 8.1 to modern 64-bit systems.
Written in portable C, Oddtext works on a Linux console, in a terminal emulator
or over SSH. An 80×25 terminal is a good starting point. It has no linked-library
dependencies beyond libc: no curses, XML library, GUI toolkit or language runtime.
The statically linked executable is roughly floppy-sized.

ODT packaging uses the standard `zip` and `unzip` utilities. Ghostscript (`ps2pdf`),
`gv`, a print spooler and a local spelling dictionary are optional.

## Build and install

On Debian or Ubuntu, for example:

```sh
sudo apt install build-essential zip unzip
git clone https://github.com/bobbimanners/oddtext.git
cd oddtext
make
./oddtext examples/demo.odt
sudo make install
```

Installation defaults to `/usr/local/bin` (override `PREFIX` if desired).
Run `oddtext report.odt` to open or create a document, or `oddtext` to start
with a blank one. Press **Alt-H** for help. For older compilers and static builds,
see the manual's installation chapter.

## Documentation

- **[User Manual](Oddtext-0.9.9pl4-User-Manual.odt)** — start here for everyday use,
  ODF theory, formatting, printing, configuration and the complete menu reference.
- [CHANGELOG.md](CHANGELOG.md) — release history.
- [HACKING.md](HACKING.md) — architecture and developer notes.
- [TESTING.md](TESTING.md) — practical testing checklist.

For bugs and feature requests, please use [GitHub Issues](https://github.com/bobbimanners/oddtext/issues).

## Repository layout

Oddtext is now part of the Oddoffice source tree. Build from this directory
with `make`, or from the parent with `make oddtext`. Shared ODF primitives
are in `../common`. Oddsheet is independently buildable and is not a runtime
dependency.

### Property dialogs

Table alignment and cell vertical alignment use the standard choice dialog.
Existing pictures offer Resize, Replace, Remove and Caption in a choice dialog;
removal defaults to Cancel. Alt-Q is the default quit shortcut across Oddoffice.

### Exchanging tables with Oddsheet

Copy a rectangular range in Oddsheet (use Edit > Copy formatted cells to
include styles), then press Ctrl-V in an ordinary Oddtext body paragraph.
A native ODT table is inserted after that paragraph. Formula results become
displayed text, not live formulas. Paste as text remains available.

To go the other way, place the cursor inside a simple rectangular table and
choose Table > Copy table. Paste in Oddsheet at the intended top-left cell.
The shared file clipboard must be enabled in both applications. Up to 256
cells can be exchanged; common cell and paragraph styles are transferred,
but merged cells, dimensions and mixed inline formatting are not reproduced.
Document cell contents are pasted into Oddsheet as literal text.

### Removing protected document content

Table > Delete table removes a complete body table, including its contents,
after confirmation. Cancel is the default; use Right then Enter to confirm.
Undo/redo works for the whole operation.

Delete or Backspace on a selection containing protected content can also
remove complete body paragraphs, tables, lists and sections in one confirmed
structural edit. Mark from the end of the preceding paragraph to the start
of the following paragraph to remove the intervening structures without
changing either neighbouring paragraph. Partial structures remain protected;
typing, paste and cut cannot implicitly remove protected content. Tracked
changes documents remain protected.


### Expanded embedded objects

View > Expand embedded objects (Alt-V, E) displays standalone image and
text-frame placeholders as bordered boxes, approximating their physical
size with the current Unicode, VT100 or ASCII line drawing. Large boxes
fit the document width and screen height; tiny boxes reserve room for
labels. The image package filename (when available) or frame name and
physical dimensions appear inside. Mixed text/image paragraphs, tables,
lists and Reveal Codes retain compact placeholders. No image decoding or
document modification occurs. Set `expand_objects = off` in ~/.oddtextrc
to default to compact view; the menu toggle is session-local.


### Embedded image resources

Newly inserted and replaced PNG/JPEG images use native ODT
`Pictures/` ZIP members and manifest entries, with relative
`xlink:href` references in content.xml. The original basename is
sanitised to a safe package name and a numeric suffix avoids collisions.
The original image file is not consulted after successful insertion.

Compressed images up to 8 MiB (the existing native renderer limit)
can be imported; the existing pixel dimension/encoding restrictions
still apply. Pending resources live in anonymous temporary files,
not in source revisions. The spool is bounded to 64 MiB and 256
resources; a successful normal save releases persisted entries.
Undo/redo and recovery retain access to uncommitted resources; an
undone insertion is not written to the package unless redone.
Existing archive resources, including unused or replaced ones, are
preserved conservatively. Older inline base64 images remain readable
and can be replaced without migrating unrelated markup.

### Structured document numbering, bookmarks and fields

Format > Document numbering (Alt-M, O) shows the ten semantic heading
levels, the paragraph styles actually in use, examples, and start values.
Choose legal numbering (1.1.1.1.) or no numbering as a preset, or edit an
individual level's decimal, alphabetic, Roman or disabled number format,
number of ancestor levels, starting value, and prefix/suffix. Heading
labels derive from native text:outline-style in styles.xml; they are
not inserted into the paragraph. Native PostScript/PDF, outline views,
text/HTML/Markdown export and native printed contents use the labels.
Imported supported numeric levels are edited lexically, retaining
their geometry and unrelated properties. Unsupported numbering formats,
non-ASCII affixes, and ambiguous levels are protected. The terminal and
native print geometry are approximate; the numbering logic is independent
of the heading paragraph style. Change semantic levels using Heading level.

Insert > Bookmark (Alt-N, K) inserts a native point bookmark with a unique
ASCII identifier. The marker is visible in the editor and Reveal Codes,
not in printed or exported text. View > Bookmarks (Alt-V, B) lists up to
256 point/range anchors and jumps to them. Invoke Bookmark at a point
marker to remove it with confirmation; referenced or ambiguous bookmarks
are protected. Range creation/editing is not yet supported.

Format > Named counters (Alt-M, Q) declares or inspects native
document-wide sequence counters. Insert > Counter field (Alt-N, V)
inserts a native increment field for an existing or new counter with a
unique reference identity. Simple decimal increments refresh in document
order during structural edits. Imported complex formulas and chapter
scopes remain protected; no arbitrary formula evaluator is installed.
Insert > Document field (Alt-N, D) inserts title, subject, author,
filename, approximate word count, date or time. Edit > Update fields
(Alt-E, W) explicitly refreshes supported caches in one undoable edit;
complex/fixed imported fields remain unchanged. Bookmark and field
atoms keep their original XML and protect the object itself while
allowing adjacent ordinary text editing. Phase 2 will use these native
counter/reference identities for automatic captions and cross-references.

### Numbered captions and cross-references

Insert > Numbered caption (Alt-N, N) inserts a native ODF sequence field
with a category label and optional caption text. For a selected top-level
standalone figure or table it adds a paragraph immediately after the object;
otherwise insert at the cursor in an ordinary caption paragraph. Figure, Table, Equation and custom category
names use independent counters. The original image caption command is
still available for unnumbered captions.

Format > Named counters (Alt-M, Q) lists occurrences and scope. Select an
existing counter to edit its reset level (0 = document, 1-10 = heading
level) and single-character separator. Chapter prefixes use the native
outline numbering; configure Format > Document numbering first.

Insert > Cross-reference (Alt-N, X) lists sequence fields and named
anchors. A reference to a sequence displays its number; a reference
to a bookmark displays the enclosing numbered chapter. Put a bookmark
in a heading to reference that heading's number. Edit > Update fields
(Alt-E, W) refreshes cached values, including forward references.
Structural edits and ODT save also refresh simple sequence references.
Unsupported imported reference formats and complex counter formulas
are retained rather than evaluated. Page references and lists of
figures/tables are not generated by this feature.

### Generated indexes and paginated references

Insert > List of figures (Alt-N, Y) and List of tables (Alt-N, Z)
create native ODF illustration/table indexes using the Figure and Table
sequence categories. Invoke the same command to refresh the protected
editor cache. Contents, figures and tables may coexist in one document.
Their printed entries and page numbers are calculated from the live
document rather than the cached index text.

Insert > Page reference (Alt-N, J) creates a native page-number
cross-reference to a named anchor or sequence. The terminal is not
paginated, so the field displays its cached value (initially ?);
PostScript/PDF output resolves the target paragraph's first page.
Caption text reference (Alt-N, W) resolves the complete text of a
simple numbered caption; complex imported captions remain protected.

Page header/footer dialogs support None, Current page, Total pages and
Page X of Y. Native ODF page-number and page-count fields are emitted;
Oddtext's renderer performs a counting pass only when required.
Page-dependent fields are not written back from the renderer. Complex
table-cell and multi-page paragraph anchor positions may be approximate.

### Multi-column sections

Format > Section columns (Alt-M, M) formats an existing simple top-level
section, or wraps selected adjacent top-level paragraphs in a new named
section. Choose one to four equal-width columns, a physical column gap,
and balanced or sequential flow. One column restores ordinary flow.
Paragraph Properties > Break before/after = column forces a column break.
Reveal Codes identifies the enclosing section and simple automatic
column settings. The terminal editor remains in logical reading order.

ODT output uses native section styles and `style:columns`, not tables
or simulated whitespace. Edits create a dedicated automatic style so
other sections sharing the old style are unaffected. The original style
is preserved. Multi-column sections of plain paragraphs/headings and
simple inline fields flow through columns in PostScript/PDF and resume
full-width text after the section. Balancing is approximate and uses
existing paragraph line metrics. Explicit column breaks are respected.
Page-number references and generated indexes use the same column flow
during their pagination pass.

Complex imported section styles (unequal column geometry, separators,
inherited properties), nested sections, notes, figures, tables and
explicit page breaks inside column sections are preserved in ODT;
the native renderer falls back to ordinary flow with a layout warning.
Page-level multi-column master layouts are not edited by this command.

### Simple text frames and interoperability

Insert > Text frame (Alt-N, Q) inserts a standalone as-character text
frame after an ordinary paragraph, or edits a selected simple text
frame. Enter width, height and plain text. The existing expanded
object display previews the frame size; the native renderer wraps
the text in the specified width and reserves its height (expanding
the printed region with a warning rather than clipping overflowing
text). Rich/floating frames remain protected.

See [ODT-COVERAGE.md](ODT-COVERAGE.md) for the post-Phase 5 coverage
and interoperability assessment. `make test-interop` is optional
and uses actual LibreOffice Writer conversions and PDF text checks;
it introduces no application runtime dependency.


### Structured authoring (Phase 6)

Select ordinary text within one paragraph before Insert > Bookmark to create
a native range bookmark. Its start/end markers are visible in the editor but
not printed. Insert > Caption/range text reference can refer to its text.
Invoke Bookmark on either marker to remove an unreferenced range. Structural
edits that increase the reference-integrity error count are refused; named
targets cannot be copied/cut as ordinary clipboard text.

Format > Named counters shows occurrence count, last cached value and reset
scope. The properties form offers Rename, Merge into existing (destination
scope wins), and Delete unused. Sequence reference IDs remain unchanged.
Protected/imported formulas and counters used by index sources are not
renamed/merged/deleted.

Edit > Update fields/indexes refreshes supported fields, owned ToC/LoF/LoT
caches and reports missing/ambiguous/unpaired references. Writer-resaved
and foreign caches remain guarded by the individual index commands.
Pagination-dependent values are resolved in print, not the terminal.

Insert > Page header/footer has a Running chapter choice (level 1 title,
number, or number and title) placed before ordinary text and page-number
fields. The native element is text:chapter; Oddtext print uses the first
level-one heading on the page, or the preceding chapter if none occurs.
More complex imported field positions, levels and page styles remain
protected or approximated. No new runtime dependencies.
