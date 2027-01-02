## Phase 6 — structured authoring

- Native single-paragraph range bookmarks and text references.
- Counter rename/merge/delete with identity preservation and guarded index dependencies.
- Update fields/indexes and reference integrity audit.
- Native level-one running chapter header/footer fields and print rendering.

# Oddtext 0.9.9pl7

### Phase 1 — structured document numbering and fields

- Explicit Document numbering manager, independent of ordinary lists:
  native ten-level heading numbering, legal/no-numbering presets, per-level
  format, ancestors, starts and affixes, and example labels. Derived
  numbering in the editor, outline, native printing and exports.
- Native point bookmarks, bookmark navigator and guarded removal; named
  reference anchors are protected inline objects, not printed text.
- Native document metadata/date/time/filename/word-count fields, named
  document-wide sequence declarations and simple increment fields.
  Refresh supported caches explicitly; simple sequences also renumber
  on structural changes. Complex imports and chapter scopes preserved.
- Undoable lexical edits, existing style geometry retained, no new
  mandatory dependencies. Cross-reference and caption automation comes
  in Phase 2.


### Package-native image resources

- Insert and Replace write standard Pictures/ members with matching
  manifest entries rather than base64 in content.xml.
- Accept compressed PNG/JPEG up to 8 MiB, subject to existing renderer
  dimension and encoding checks. Pending resources use a bounded private
  temporary-file spool, independent of structural XML revisions.
- Print, resize, recovery, Save As, undo and redo can resolve pending images.
  Saves verify each new member and manifest before installing the archive.
  Existing resources are never overwritten or garbage-collected.
- Legacy inline images remain readable; only replaced/new images use
  the new package representation. Unsafe or malformed manifests refuse
  image insertion/replacement instead of discarding existing entries.


### Changes in 0.9.9pl7 — Oddoffice consistency

- Colour and line drawing now use the same full-screen live-preview chooser
  and shared palettes as Oddsheet. Arrow keys, mouse and Esc/Enter agree;
  changing the line style repaints the chooser rather than the document.
- `autosave = 60` in the RC file controls the recovery interval (0 disables
  periodic recovery); the historical ODDTEXT_AUTOSAVE_SECONDS override still
  wins. Reload preferences applies the interval immediately.
- Theme aliases white/light and black/mono are accepted by both applications.
- File menu groups file operations, page setup, printing/export and recovery;
  Quit is last, as in Oddsheet.

### Changes in 0.9.9pl6 — portable list layout

- New bullet and numbered list styles encode 24pt per nesting level
  and a 5pt label gap, matching native print defaults.
- Saving repairs bare levels in older Oddtext automatic list styles;
  existing explicit positioning and other list styles are preserved.


### Changes in 0.9.9pl5 — exit dialog and activity feedback

- Unsaved-change confirmation has OK (discard), Save and Cancel buttons;
  Cancel is selected by default. O discards, S saves, Esc cancels.
- Normal exit clears the terminal after restoring its settings.
- A delayed activity spinner runs during startup/open, save, ODT tree
  construction and PostScript typesetting. CLI output is unaffected.
- Fixed a mixed declaration in the formatting inspector for GCC 2.95.

### Changes in 0.9.9pl4 — background print preview

- File > Print preview launches the configured viewer in the background
  and returns to the editor as soon as it starts. Each preview is a
  separate snapshot of the live buffer; later edits do not change it.
  Closing Oddtext does not close an existing preview. A detached helper
  deletes its private PostScript file when the viewer process exits.
  The command must remain running for the lifetime of its preview (e.g.
  use `gv %s` directly rather than a script that backgrounds gv).
- Missing or non-executable viewers report an immediate launch error.
  Printing and PDF conversion still wait for completion. No new dependencies.

### Changes in 0.9.9pl3 — document finishing

- **Format > List numbering (Alt-M, L)** on a numbered item: set its
  number (1–999999), restore automatic item numbering, continue a previous
  compatible sibling list (even across intervening paragraphs), or restart
  the current list at 1. The last two change the list, not just the
  selected item. Native ODF start-value, continue-list and
  continue-numbering attributes survive save/reopen. Existing list-level
  start values and explicit continuation references are read. Simple
  numbering-aware editing, including Enter to split an item, works;
  structural moves/unwrap of identity-bearing or complex lists may still
  be refused rather than invalidate references.
- **Insert > Contents / refresh (Alt-N, C)** still stores an unpaginated
  native ODF index cache for editing. PostScript (and therefore PDF and print
  preview) lays out an up-to-date contents with dotted leaders and actual
  printed page numbers. Two passes include the contents' own space in
  pagination. Outline levels indent entries and long entries wrap.
  The first Oddtext-generated index is rendered this way; foreign indexes
  are not regenerated. No pagination cache is written back to the ODT.
  Update Index in Writer to generate page numbers for Writer's layout.
- **Insert > Figure caption (Alt-N, U)**, or choose C after invoking
  Picture at a standalone image. Add or edit a caption below the image;
  a blank caption removes it. New captions use the common, editable
  Figure Caption paragraph style (centred and italic initially). Captions
  are normal ODF text, editable on screen; sharing the style does not
  imply automatic figure sequencing. Rich captions are edited directly
  rather than simplified by the dialog. Images and captions stay together
  in PostScript when they fit; deleting an image preserves caption text.
- **Ctrl-F / Ctrl-G**: Find and Replace have Case and Match selectors
  (Match case / Ignore case, Any substring / Whole words). The options
  persist during the session and apply to repeat searches and Replace
  Next/All. Whole words treat adjacent letters, digits and underscores
  as word characters; case folding is simple and locale-dependent.
  Edit > Find previous (Alt-E, V) wraps backwards. Protected/mixed-style
  runs still cannot be replaced silently.
- **Table > Table formatting (Alt-G, F, C)** sets the selected logical
  column's physical width. Widths belong to native table-column styles,
  not the cells. A repeated declaration is split only as necessary, while
  other column attributes/styles remain intact. Missing declarations are
  added. Printing respects fixed widths and distributes remaining width
  among automatic/relative columns; widths are scaled if page or table
  constraints require it. Extremely narrow columns may force a fallback.
- All document changes are undoable, including caption style creation.
  Updated Using Oddtext help and tester checklist. No new linked or
  mandatory runtime dependencies.

### Changes in 0.9.9pl2 — Won't be big and professional like GNU

- Format > Alignment and paragraph-scope Properties now affect all visible
  paragraphs touched by a mark, including partial paragraphs. A mark ending
  at column zero excludes that last paragraph. The operation is one undo
  step; if any selected paragraph is protected or has an unresolved style,
  no paragraph changes. Keep the mark to apply more properties. Insert >
  Page break before remains a single-paragraph command.
- In Properties (Alt-P), select one property and press R (inherit) to
  remove its local automatic-style override. In character scope this works
  on marked text, the current run or the active typing style. Shared named
  and default styles may also have one local property removed with R after
  confirmation. Unlike assigning a normal value, this restores inheritance
  and allows later parent-style edits to propagate. Other properties, named
  styles and unrelated XML are preserved. Unsupported complex tab sets
  and protected markup are refused.
- Format > Named styles (Alt-=): R renames a style's visible ODF display
  name; its internal identity and every existing reference remain intact.
  Delete (or D) removes an unused style after confirmation. The check
  includes content, style inheritance, header/footer references, other
  known XML, and additional XML/RDF package members; possible references
  or unreadable XML prevent deletion. Default styles cannot be deleted or
  renamed. Rename and delete are undoable, including after a save.
- No new dependencies. See TESTING.md.

### Changes in 0.9.9pl1 — page numbering and scientific text

- Insert > Page header / Page footer now supports one live, decimal
  current-page field between optional prefix and suffix text. Tab to Page
  number and choose Current page with Right or F4. A field with no literal
  text is allowed. This is an actual ODF field, not a typed numeral;
  PostScript calculates the number of each printed page. Complex imported
  running text and other kinds of page-number field remain protected.
- Format > Superscript (Alt-M, R) and Subscript (Alt-M, T) toggle native
  ODF text position on selected text or subsequent typing. Choosing one
  replaces the other; toggle again to return to normal baseline. Character
  Properties can also set a custom baseline and relative font size.
  Terminal text cannot actually be raised/lowered; Sup/Sub status
  indicators show the effective style. PostScript renders scaled glyphs
  on shifted baselines and HTML/Markdown use semantic sup/sub tags.
- Insert > Special character (Alt-N, R) offers named symbols, punctuation,
  accented letters, Greek and mathematics. C opens a custom hexadecimal
  Unicode code-point entry (e.g. U+03C0). Unsupported control characters
  and invalid code points are rejected; use an appropriate Unicode
  terminal for display. PostScript uses standard Symbol font fallback for
  common Greek and mathematical glyphs, with the usual warnings for
  other unsupported glyphs. Symbol is not weight/italic matched.
- See TESTING.md for a short practical test checklist. No new dependencies.

### Changes in 0.9.9 — multi-field dialogs

- Common forms use Tab / Shift-Tab or Up / Down to move between fields;
  Left / Right, Home / End, Backspace, Delete and Ctrl-U edit text.
  Choice fields use Left / Right or Space, or F4 for a scrolling picker.
  Enter or the OK button accepts the entire form; Esc or Cancel discards
  staged input. Mouse clicks select fields. Invalid values keep the form
  open with a diagnostic. Forms scroll on narrow or short terminals,
  retain staged values when resized, and repaint only the active field
  and help line while typing.
- File > Page setup (Alt-F, G) has individual width, height and four
  margin fields. Alt-A picks A4, Alt-L Letter, Alt-G Legal and Alt-O swaps
  width and height (the margins are retained). Dimensions use explicit
  units, e.g. 210mm, 8.5in or 72pt. Invalid geometry cannot be applied.
- File > Document metadata (Alt-F, M) exposes all six supported fields
  together. Blank removes a field. Complex or duplicated imported fields
  are marked protected and left unchanged; other simple fields remain
  editable. All changed metadata fields form a single undo transaction.
- Edit > Replace (Ctrl-G) has search text, replacement and Next/All scope
  in one form. An empty replacement deletes the matches; empty search
  text is rejected. Cancel leaves the search and document unchanged.
- Insert Table and Merge Cells use separate numeric row and column fields
  with validation. New unmarked hyperlinks allow a target and display
  label in one form (blank label uses the target); marked text becomes the
  display label.
- Named styles > New includes a Parent style selector using readable
  common style names, initially set to the selected manager entry.
  F4 opens the full parent list; no internal XML names need be typed.
- Header and footer dialogs state which master page they edit. If several
  exist, select one from a list. Complex running text remains protected.
- Edit now separates the shared clipboard commands from local editing
  with a labelled divider. Existing keyboard shortcuts are unchanged.
- No new dependencies.

### Changes in 0.9.8 — usability, formatting and dialogs

- Format is organised into character formatting, paragraph/style commands
  and list commands. Font family (Alt-M, F) and Font size (Alt-M, Z)
  offer common values and a Custom entry (C). A font can be named without
  installing it locally; sizes can be typed as points (e.g. 18) or ODF
  lengths/percentages. Like Bold and Italic, these commands affect the
  marked text or subsequent typing, not the whole document.
- Strikethrough (Alt-M, K) is a proper ODF character property, retained
  by the shared clipboard and rendered in PostScript and HTML/Markdown.
  The text display uses SGR 9 where available; terminals without this
  attribute still retain the formatting and show an S in the status flags.
- Alignment (Alt-M, A) directly sets the current paragraph's alignment
  using the four-choice picker. Shared/default alignment is still editable
  in Properties or Named styles.
- Every property in the inspector has a contextual explanation. Weight,
  font style, underline, strike, alignment, page breaks and keep rules use
  choice lists. Free-form values display the expected syntax. Home/End and
  PgUp/PgDn also navigate the inspector.
- Most text input now uses an editable modal dialog rather than the status
  line, with Left/Right, Home/End, Delete, Backspace and Ctrl-U. Heading
  level and live spell suggestions remain small status-line commands.
  Header and footer inputs explain that blank removes the shared text.
- Insert/replace Picture uses the normal directory picker, filtered to
  PNG/JPEG (Alt-A displays all files). Type a path directly or select a file.
- View separates views from navigation, and Help > Using Oddtext is
  sectioned and reflows at terminal width.
- About distinguishes the libc-only linked binary from external ODT
  zip/unzip helpers and optional printing utilities. No new dependencies.

### Changes in 0.9.7 — embedded picture editing and keep-next

- Insert > Picture (Alt-N, M) takes the path of a local PNG or JPEG
  and a physical width (e.g. 3in or 8cm). The height is computed from
  the pixel aspect ratio. A new standalone as-character image is
  inserted after the current ordinary body paragraph, or reused in
  an empty style-safe paragraph (its existing style is retained).
  The text view displays a protected image placeholder.
- Invoke Picture again at that standalone image to Resize (R),
  Replace (P), or Remove (D, with confirmation). Resize and replace
  preserve the frame's aspect ratio according to the selected raster
  and retain unrelated frame markup. Removal leaves the containing
  paragraph. All operations are undoable and included in recovery
  and normal ODT save. Inline/mixed/floating objects, relative-size
  or transformed frames and complex image markup remain protected.
- Images inserted by Oddtext use the standard ODF office:binary-data
  mechanism, with base64 raster bytes inside content.xml. No external
  image link or additional package resource needs to be managed.
  Writer can open these images and may externalise them to Pictures/
  on its own save. Existing package members are preserved even after
  replacement/removal, since other elements might still refer to them.
- PostScript renders inline PNG/JPEG using the same compressed-image
  path as Pictures/ package members. JPEG uses Level 2, PNG Level 3;
  unsupported encodings and invalid data are refused or print an image
  placeholder with a warning. Inserting or replacing is limited to
  512 KiB compressed data, <=8192 pixels per dimension and <=16 million
  pixels, with the earlier PNG/JPEG decoding restrictions. Large images
  can exhaust the normal XML/source-history limits; save and reopen.
- The keep-with-next lookahead now uses the actual measured first row
  group of a table (including its header and first body group where
  they fit), or the scaled dimensions of a complete standalone image.
  Thus headings can move with either; explicit page breaks and
  over-page-size constraint warnings still take precedence. Rows
  taller than a full usable page continue to fall back to text.
- No new dependencies or raster library.

### Changes in 0.9.6 — table merge, split and formatting

- Alt-G (table navigator): move to the upper-left cell and press M.
  Enter the number of rows and columns to merge (e.g. 2 3). The anchor
  retains its existing content and styles; every other cell must be
  unmerged and empty. Their original empty paragraph markup and cell
  styles remain in native ODF covered cells. S splits the selected
  merged cell (including when the navigator is on a covered position).
  The Table menu exposes the same commands at the text cursor.
- Merge and split validate explicit rectangular geometry, spans and
  protected attributes, and are undoable. Split supports repeated
  empty covered slots. Repeated anchors/rows, malformed grids,
  protected/typed/formula cells and merges across a header/body group
  boundary are refused. A split of an imported self-closing covered
  slot may inherit the anchor's cell style if none was supplied.
- Table > Table formatting (Alt-A, F), or F in the table navigator:
  W table width (physical length or percentage), A table alignment,
  B whole-cell solid border/none, G background, P padding, V vertical
  alignment, H minimum row height. Enter colours as #RRGGBB or use
  transparent for background; dimensions use pt, in, cm or mm.
  Width and alignment are separate properties; select left/center/right
  instead of automatic alignment for a narrower table.
- Each edit creates a local automatic table/row/cell style or clones
  the existing local style, retaining unknown unrelated markup. Other
  cells using the original style are unchanged. Competing local
  absolute/relative widths and side-specific borders/padding are
  replaced by the explicitly chosen setting. Named styles outside
  content.xml and inherited default-cell style cases are conservatively
  protected. The editor's text view remains text-based; these properties
  affect native ODT and PostScript rendering.
- PostScript no longer warns for the ordinary equal-width columns of
  an unstyled Oddtext-created table. Mixed widths still use a documented
  approximation. No new dependencies.

### Changes in 0.9.5 — shared formatted clipboard

- Independent Oddtext processes running as the same user on the same
  host can exchange text and supported formatting. Mark text normally
  (Alt-K then move, Shift-arrows, or Ctrl-A), then use Edit > Copy shared
  (Alt-E, B) or Cut shared (Alt-E, J). In the destination instance use
  Edit > Paste shared (Alt-E, H), or Paste shared as text (Alt-E, I).
  Ordinary Ctrl-X/C/V still use the exact, in-process clipboard.
- To make the shared clipboard your regular one, add these preferences
  to ~/.oddtextrc (Options > Reload preferences):
  
      bind.cut-shared = Ctrl-X, Alt-X
      bind.copy-shared = Ctrl-C, Alt-C
      bind.paste-shared = Ctrl-V

  The menu still offers both sets of commands.
- The shared clipboard stores a small native ODF content.xml fragment.
  Supported effective paragraph and character properties, including
  inheritance, are flattened into independent automatic styles.
  Destination style names are generated locally; same-named source and
  destination styles cannot collide. Font families and absolute sizes,
  colour, emphasis, alignment, paragraph spacing and tabs are supported.
  Unspecified fonts/sizes follow the destination. Named-style identity,
  advanced typography and unknown style properties are not transferred.
  An inline paste keeps the destination paragraph style; new paragraphs
  can adopt portable paragraph formatting and heading levels.
- Paste as text discards source formatting and retains destination
  paragraph styling. Source plain text remains plain when pasted into
  plain text. Ordinary structural safety checks remain in force:
  protected objects, cross-container selections, whole tables/lists,
  links, notes and images are not transferred by this clipboard.
  Copying ordinary text within one table cell or list item is possible.
  Cut publishes successfully before deleting anything; each paste/cut
  is an undoable edit. Undo does not roll back the shared file.
- The fragment is private, in ~/.oddtext-clipboard/content.xml. The
  directory must be account-owned and mode 0700; the file is mode 0600,
  written via an atomic rename. No sockets, daemon, external process or
  network requests. It persists until replaced or cleared via Edit >
  Clear shared clipboard (Alt-E, O). Do not use the shared clipboard
  for sensitive material if you do not want it retained on disk.
- Bounded to 512 KiB XML, 65,536 code points, 512 paragraphs, 256
  style/path mappings and 8,192 XML nodes. Oversized/protected fragments
  are refused without replacing a usable clipboard. No new dependencies.

### Changes in 0.9.4 — tab stops, fonts and print geometry

- Formatting inspector (Alt-P, paragraph scope) now exposes Tab distance
  and Tabs. Enter, for example, `1in:L 3in:R:. 4in:D, 5in:C` for left,
  right (with dot leaders), decimal-comma and centre stops. Use ascending
  positions and L/R/C/D (D defaults to decimal point; D, selects comma).
  Optional leaders are :. :- :_. Enter `none` for an empty custom set.
  Stops are saved as real ODF tab-stop elements, including named styles;
  unsupported imported tab-stop markup is preserved instead of rewritten.
- PostScript uses those stops, inherited tab distance, and matching
  proportional character metrics during both measurement and printing.
  Oversized fields wrap with an approximation warning when necessary.
- Font selection adds Palatino, Bookman, AvantGarde, NewCenturySchlbk and
  Helvetica-Narrow, including their bold and italic variants. Configure
  `font_map.Calibri = Helvetica` in ~/.oddtextrc, for example, to select
  a local PostScript substitute without modifying any ODT font requests.
  Times, Helvetica and Courier remain available. Font programs come from
  the PostScript interpreter, not Oddtext; arbitrary embedded fonts are
  not supported.
- The table print engine now understands physical/relative table width,
  consistent relative column weights, centre/right/margins alignment,
  row/minimum row height (expanded if necessary to avoid clipping), and
  top/middle/bottom cell alignment. Mixed or nested column definitions and
  advanced border collapse remain approximate/unsupported.
- No additional build or runtime dependencies.

### Changes in 0.9.3 — optional local spell check

- Edit > Spell check (Alt-E, S) scans the live document from the beginning
  and highlights each unknown word in context. Press 1–3 for a displayed
  suggestion, R for a typed replacement, Enter to skip once, I to ignore
  that word for this session, or Esc to stop. Every accepted correction is
  individually undoable; stopping does not discard accepted corrections.
- Use a UTF-8 one-word-per-line dictionary file. In `~/.oddtextrc`,
  `spell_dictionary = auto` (default) checks `/usr/share/dict/words` then
  `/usr/dict/words`; alternatively set it to the absolute path of your
  preferred local word list (for example, a British or Canadian list if
  installed). Options > Reload preferences picks up the setting.
  No dictionary is bundled or downloaded. The application still works
  normally with no dictionary installed.
- The checker uses packed word storage, deduplicated sorted indexes and
  binary lookup. Suggestions are bounded single-edit searches (transposition,
  deletion, substitution, insertion) of ASCII words, not a full morphology
  engine. Lookup is case-insensitive using the current C locale with an
  ASCII/Latin-1 fallback; straight and curly apostrophes compare alike.
  No Unicode normalisation, per-span language selection or grammar checking.
- Read-only blocks, protected inline atoms, numbers/identifiers and mixed
  formatting are conservatively skipped rather than rewriting their XML.
  The lexicon is limited to 4 MiB and 300,000 entries; malformed records
  are ignored. Ignore-all is session-only; the dictionary is never modified.
  No new executable or linked dependency, network use or background checking.

### Changes in 0.9.2 — paragraph pagination

- The PostScript paragraph engine plans wrapped lines before painting them.
  It chooses page boundaries using actual line heights and pending footnote
  space; it no longer has to commit each line before considering the next.
- The formatting inspector (Alt-P, paragraph scope) exposes five more native
  ODF properties: Break after (auto/page), Keep with next and Keep together
  (auto/always), Orphan lines and Widow lines (1–100). These apply to local,
  named and document default styles and survive ordinary ODT save/undo.
- Ordinary formatted paragraphs default to two widow/orphan lines; headings
  default to keep together and keep with the next ordinary text paragraph.
  Explicit ODF values override those defaults. Plain text keeps the old
  one-line minimum. Explicit page breaks take precedence.
- Keep-next lookahead handles up to 16 following text paragraphs, including
  heading chains. At that release it did not keep a heading with a following image or
  table (added in 0.9.7). Rules that exceed the usable page size relax with a warning instead
  of dropping text or generating empty pages. Table rows still paginate
  according to their own grid constraints.
- Fixed a potential character buffer overrun when printable note references
  become longer than their projected placeholders. No new dependencies.

### Changes in 0.9.1 — merged tables in PostScript

- Imported ODT tables now print horizontal and vertical cell spans as
  unified rectangles. Covered slots do not introduce extra grid lines.
  Wrapped paragraphs and lists are laid out within the complete cell.
- Row heights are measured before printing. Rows joined by vertical spans
  stay on the same page; leading ODF header rows repeat on continuation
  pages when they fit. Cell padding, solid borders (including side-specific
  borders and explicit none), and flat background colours are honoured.
  Unstyled cells retain the previous default grid. Shared borders are
  painted independently rather than fully implementing ODF border collapse.
- Malformed geometry, repeated anchor cells or rows, nested tables and
  groups taller than the usable page still fall back to paragraphs with
  a warning. Column width resolution and pagination remain approximate;
  this is not yet a full ODF typesetting engine.
- Regression tests include the bundled imported-table.odt, vertical spans,
  styled cells, invalid maps and multipage tables with repeated headers.

### Changes in 0.9.0 — formatting diagnostics

- View > Formatting diagnostics (Alt-V, I), or `oddtext --diagnostics file.odt`, reports named/default/automatic style definitions, paragraph and span counts, protected blocks, unresolved paragraph styles and safely mergeable spans. It inspects current XML, including unsaved edits.
- Direct edits of simple automatic styles reuse an existing identical Oddtext-generated definition (or the unchanged source definition) when its complete XML differs only in the style name. Unknown attributes or nested properties bypass reuse.
- Automatic style names without any matching XML attribute in content.xml or styles.xml are review candidates only. Nothing is removed; extensions and other package members might reference them. Large/protected documents skip the potentially expensive canonicalization scan.


### Changes in 0.8.9 — HTML and Markdown exports

- `oddtext --html file.odt` and `oddtext --markdown file.odt` write UTF-8 to stdout.
- File > Export HTML (Alt-F, H) and Export Markdown (Alt-F, K) export the live buffer without changing its format or revision. Existing files are never overwritten.
- Semantic headings, paragraphs, nested lists, inline emphasis, hard breaks, safe links and tables. HTML tables are also used inside Markdown to retain multi-paragraph cells.
- HTML is standalone, with no external resources. Images and notes remain placeholders; complex/repeated table geometry and unsafe link destinations are reported. Visual fidelity is not the goal of semantic export.


### Changes in 0.8.8 — embedded pictures and printable notes

- A standalone as-character image in an ordinary paragraph prints at its
  ODF frame size (scaled down if needed). Baseline RGB/grey JPEG uses
  PostScript Level 2 DCTDecode. Noninterlaced PNG uses Level 3 FlateDecode,
  including indexed, greyscale, RGB and 8-bit grey/RGB alpha (white backdrop).
  The language level is chosen conservatively by the embedded filename.
  No image-decoding library is linked into Oddtext. PNG chunk CRCs, sizes,
  JPEG headers and literal package paths are checked before emission.
- Floating or mixed text/image paragraphs, interlaced PNG, tRNS, progressive
  or CMYK JPEG and unsupported/corrupt pictures retain placeholders.
  Images are limited to 8 MiB compressed, 8192 pixels per dimension and
  16 million pixels total. The printer interprets compressed raster data;
  not every possible corruption inside a compressed stream is detected.
- Direct simple footnotes receive a numeric reference, and their text is
  reserved above the footer and painted on the reference's page. Endnotes
  print in a separate Notes section. Table footnotes and oversized notes
  fall back to that section, with a warning. Notes use plain nine-point
  Times and a common sequential numbering scheme; rich styles and custom
  citation formatting are not reproduced. Complex note bodies remain
  placeholders. The note preflight has a 64 KiB total text bound.
- All printing remains read-only. Embedded resources are read only from
  the original unchanged ODT, never retrieved from external URLs.

### Changes in 0.8.7 — print workflow and page setup

- File > Print (Alt-F, T) prints the current buffer after confirmation.
  File > Print preview (Alt-F, V) launches a PostScript viewer (background as of pl4).
  File > Export PDF (Alt-F, E) and `oddtext --pdf file.odt > file.pdf`
  use optional Ghostscript `ps2pdf`. A private temporary PostScript file is
  cleaned up on normal completion, including command failure.
- `print_command = lpr %s` and `preview_command = gv %s` in `~/.oddtextrc`
  select the command and arguments. Whitespace separates arguments, `%s`
  is an entire filename argument (appended if absent), and no shell, quoting,
  piping or globbing is supported. Viewers must remain running while using the
  temporary file. Commands are started with stdin/stderr redirected to /dev/null.
- File > Page setup (Alt-F, G) edits a single shared page layout. The form
  accepts width, height, left, right, top and bottom margins in physical
  units (e.g. 210mm, 297mm and 20mm margins). Alt-O swaps dimensions for
  landscape. Changes are undoable. Multiple-master or missing layouts
  are refused.
- Output commands neither save nor alter the live document; PDF export
  refuses existing paths. No new mandatory runtime dependencies.

### Changes in 0.8.6 — PostScript tables and page furniture

- Simple rectangular tables print as bordered grids, with proportional wrapping
  and row heights determined by the tallest cell. Rows paginate atomically.
  Direct physical column widths are honoured when available; otherwise equal
  widths are used. Borders and padding are deliberately uniform.
- Merged, nested, repeated and oversized rows retain the paragraph fallback
  with a rendering warning. Table header rows are not repeated yet.
- Regular first-master headers and footers reserve space on each page.
  Single paragraphs, paragraph styles and decimal `text:page-number` fields
  are supported. Complex variants, spans and fields are approximated with
  warnings. Exact ODF page furniture geometry is not yet implemented.
- The export is read-only, including when invoked on unsaved content.

### Changes in 0.8.5 - new name and source readability

- Renamed the application, executable, configuration and recovery paths,
  environment variables and newly generated ODF identifiers to Oddtext.
- Reformatted C sources and headers, clarified many local identifiers, and
  added function-purpose and module comments. No new editing or printing
  features are intended in this release.
- No migration of old application-specific configuration or recovery paths.
  Existing ODT files remain ordinary ODF files; old generated list/index
  identifiers are not recognized as Oddtext-owned structures.
- PostScript tables, headers, footers and page numbering remain pending.

### Changes in 0.8.4 — shared default styles and alignment

- Format > Alignment opens the alignment property directly. Choose Left,
  Centred, Right or Fully justified with arrows/Enter or L/C/R/J.
  The inspector defaults to the current paragraph; N edits its shared named
  style (or the inherited default), D edits the document paragraph default.
- Format > Document default style opens the same inspector in shared default
  scope, with Alignment selected. Shared changes require confirmation.
- Alt-=, E on Default paragraph style and Alt-T, E on a paragraph
  `style:default-style` (or its property children) open the shared editor.
- Existing explicit overrides remain intact; shared edits are undoable.
- The PostScript table/header/footer increment is still pending.

### Changes in 0.8.3 — native PostScript, first increment

- `oddtext --postscript report.odt > report.ps` (also works on plain text).
  Send to a PostScript printer with `lpr report.ps`, or use Ghostscript
  `ps2pdf report.ps report.pdf` if installed. No renderer is needed for export.
- File > Export PostScript (Alt-F, P) writes the current live buffer,
  including unsaved changes, to a new file. It refuses existing files
  and does not change the document name, dirty state or undo history.
- Independent proportional layout: standard Courier, Helvetica and Times
  faces, font sizes, bold, italic, underline, text colour, alignment,
  paragraph margins/indent/spacing, basic bullets and numbered lists,
  hard line breaks, tabs, wrapping, automatic and manual page breaks.
- First master-page geometry from styles.xml (Letter, one-inch margins
  when absent). Page layout is an approximation, not Writer's rendering.
- Western Latin/Windows punctuation encoding; other characters become `?`
  with a warning. Font substitutions and unsupported projected content
  are reported on stderr (CLI) or in a warning screen (editor).
- Tables are currently printed paragraph-wise; notes and images remain
  placeholders. Headers, footers, page fields, multiple master pages,
  floating objects, complex typography, custom list geometry, widow/orphan
  control and exact rendering fidelity are future work. Use LibreOffice
  for faithful rendering of such documents. No font programs are bundled.

### Changes in 0.8.2 — plain text interoperability

- Open UTF-8 text from the command line or File > Open (.txt files are
  shown alongside .odt; Alt-A shows other extensions). ZIP/ODT content
  is recognized even if misnamed. Invalid UTF-8, binary controls and mixed
  line endings are rejected rather than silently converted.
- Text uses the same document model as ODT, with a paragraph for each
  physical line. No synthetic paragraph gaps in text mode. Save preserves
  spaces, tabs, blank lines, final newline, UTF-8 BOM and uniform LF, CRLF
  or CR endings. No wrapping is written to disk.
- Save As .odt promotes text to an ODT document, including any formatting.
  Save As .txt saves an unformatted new/text-origin document as text.
  Existing ODT and formatted buffers require explicit confirmation to
  export a separate text copy; the active document and dirty state remain
  unchanged. Open the copy to make it the active plain document.
- [TXT] and [TXT+fmt] distinguish text-origin buffers; [ODT] identifies
  ODT. Normal Save from a formatted text buffer offers Save As ODT.
  Format detection is conservative for structure, styles and metadata.
- `oddtext --text file.odt` emits a UTF-8 LF text projection to stdout,
  independent of screen wrapping or folding. Lists retain textual labels;
  tables are paragraph-wise and opaque objects may be placeholders.
- Recovery remains ODT, retaining any formatting. Atomic writes, external
  change detection, no-clobber Save As and symlink safeguards still apply.

### Changes in 0.8.1 — Phase 3, view folding and references

- Alt-5 folds/expands the section at or enclosing the cursor. Alt-6 expands
  all sections. A fold is a view-only operation; save retains all hidden text.
  Click the folded marker to expand it. Jumping to hidden content reveals it.
  Selecting text expands all folds; editing commands expand first and must
  be repeated. The full-screen outline retains its independent folding state.
- Alt-7 toggles a clickable outline pane with the current section highlighted.
  The pane automatically hides below 76 terminal columns and returns on resize.
- Alt-3 / Alt-4 jump to the previous/next projected direct hyperlink, footnote
  or endnote. No external links are opened; nested/protected references not
  represented as inline objects are outside this navigation feature.
- All new commands are available in View and configurable through key bindings.

### Changes in 0.8.0 — Phase 3, document navigation

- View > Previous heading (Alt-8) and Next heading (Alt-9) jump directly
  between semantic headings. No formatting changes are made.
- Alt-Y opens the full-screen outline, initially selecting the heading at
  or immediately preceding the cursor (or the first heading). Left folds
  a branch or selects its parent; Right unfolds it. Home/End and PgUp/PgDn
  navigate the visible outline. Mouse selection and scrolling remain available.
- M marks an entire logical heading section, including subordinate headings,
  in the normal editor. Existing protected-content editing rules still apply.
- +/- changes the selected heading level, while P/D promotes/demotes the
  heading and all subordinate headings in one undo step. Named styles are
  not changed. Out-of-range or protected headings prevent the operation.
- U/J moves a complete heading section up/down past an adjacent sibling of
  the same outline level, preserving XML and embedded resources. Only
  top-level sibling ranges composed of whole paragraphs, headings, lists,
  tables and named sections are supported. Nested heading cuts, unfamiliar
  top-level structures and non-whitespace boundary markup are refused.
  Refresh a cached table of contents separately if needed. Undo/redo uses
  the existing structural history and memory limits.
- Outline redraws use the normal row cache; outline folding is local to the open
  outline and does not change the document.

### Changes in 0.7.4 — Phase 2, running text and inline-object editing

- Insert > Page header (Alt-N, I) and Page footer (Alt-N, O) create,
  edit or remove a regular single-paragraph header/footer in a master
  page in styles.xml. If several master pages exist, specify the internal
  master-page style name (see ODT structure). Existing paragraph styling
  is preserved for nonempty edits. Complex headers/footers, page-number
  fields and removal of a regular header/footer with alternate-page
  variants are refused. Final layout and printing remain the renderer's
  responsibility. All changes are undoable and recoverable.
- Text directly surrounding hyperlinks, footnotes, endnotes, inline images
  and drawing frames can now be typed, deleted or replaced within a single
  paragraph. Inline objects themselves are immutable projections; the
  original XML subtree is emitted exactly once even when adjacent objects
  have identical XML. Linked character formatting remains visible.
  The status bar shows INLINE LOCK and protected objects are dimmed.
- The same Insert commands edit simple existing link targets and note
  bodies. Object labels, nested objects, paragraph splitting/joining,
  clipboard and formatting operations in inline-locked paragraphs remain
  guarded. Use the ODT structure inspector for complex XML. Other unknown
  inline elements and tracked changes continue to protect the paragraph.
- Three regression tests exercise exact object preservation, undo, header
  and footer creation/edit/removal, and refusal of complex running text.

### Changes in 0.7.3 — Phase 2, document metadata and contents

- File > Document metadata (Alt-F, M) edits title, subject, description,
  creator, initial creator and language, one field at a time. Clearing a
  field removes it. Edits are undoable, participate in crash recovery and
  preserve other metadata and package members. Existing documents with
  missing metadata or complex selected fields are left untouched.
- Insert > Contents / refresh (Alt-N, C) inserts a native ODF table of
  contents before the current top-level paragraph. Choose outline depth
  1–10. The cached title and heading entries appear as protected paragraphs.
  Invoke the command again to refresh Oddtext's own cache; unchanged
  caches do not generate undo revisions. Imported indexes are not rewritten.
  Protected headings and headings in tables are excluded from the local
  cache. At this release the cache was unpaginated; pl3 adds page
  numbers at native print time. In LibreOffice use Update Index to
  regenerate for its own layout.
- New documents have a named Standard paragraph style for index templates.
- Three new regression tests cover metadata preservation, save/undo/redo,
  metadata in new documents, and contents insertion and refresh.

### Changes in 0.7.2 — Phase 2, sections and inline objects

- Insert > Section wraps the current top-level paragraph or marked adjacent
  top-level paragraphs/headings in a named ODF section. It preserves the
  paragraph XML and refuses existing section names or complex selections.
  This is an ODF content section, not a new page style or pagination break.
- Insert > Footnote / Endnote inserts a simple single-paragraph ODF note at
  the cursor. Note numbering/layout is delegated to a full ODF renderer.
  The containing paragraph is protected; undo and the structure inspector
  remain available. Run the same command to edit a single simple note of
  that type, or clear its text and confirm removal. The terminal shows a
  note placeholder, not its body. Complex notes and notes in tables are
  not editable through the note command.
- Inline images and frames now show [Image] or [Frame] placeholders instead
  of disappearing from the text projection. Their XML and resources are
  preserved; no graphical rendering or new image import is implemented.

### Changes in 0.7.1 — Phase 2, style status and insertion

- Status line shows paragraph (`P:`) and character (`C:`) style names,
  using display names and named bases where possible. An asterisk denotes
  a direct style override over a named base.
- Insert > Page break before toggles a manual ODF break-before property
  on the current ordinary paragraph or heading, with a visible marker.
  Direct page breaks are not repeated on splitting an ordinary paragraph.
  This is not a pagination engine.
- Insert > Hyperlink inserts a standard ODF hyperlink around marked text
  of one formatting run, or prompts for a new label at the cursor. Linked
  paragraphs remain protected from ordinary text edits; undo and the XML
  inspector remain available. The command can update the target of a single
  existing hyperlink; the XML inspector can select individual links. Links
  are never opened by the editor.


### Changes in 0.7.0 — Phase 2, named styles and headings

- Format > Join lists merges compatible adjacent list containers, from the
  first list or an empty intervening paragraph. Individual items and their
  paragraph styles are retained. Backspace/Delete in an empty paragraph
  between compatible bullet lists also joins them. For numbered lists,
  use the explicit command (numbering may continue rather than restart).
  Differently styled lists and complex wrappers remain protected; equivalent
  Oddtext-generated list styles can be joined even with distinct names.
  Undo restores the original lists and intervening paragraph.

- Format > Named styles (Alt-=) lists common named styles only. Tab toggles
  paragraph/character families; N creates a common style in styles.xml,
  optionally inheriting from the highlighted style (clear the parent field
  with Ctrl-U for no parent). E opens the shared style property editor;
  Enter applies the highlighted style. Automatic styles remain available in
  the original paragraph picker and in the structure view.
- Paragraph styles apply to all paragraphs intersecting a marked range,
  excluding a final paragraph when the range ends at its start. Protected
  paragraphs cause the entire operation to be refused. Heading levels are
  retained when applying a named style through the new manager.
- Named character styles apply as an inner span over marked text, retaining
  the other style layers. Without a mark, they set the style for subsequent
  typing; movement cancels typing mode as usual. Reapplying the same inner
  style does not add another span. The first character-style entry explicitly
  clears character formatting (or sets plain typing with no selection).
- Format > Heading level (Alt-0) sets semantic outline levels 1–10 (0 for
  an ordinary paragraph) without changing the existing paragraph style.
  The original quick picker still offers styled Heading 1 and Heading 2.
- Style creation and application are separate undoable operations, subject
  to the existing history budget. New definitions are inserted lexically
  in styles.xml; unknown style declarations and other members are preserved.

### Changes in 0.6.7 — Phase 1 editing, final increment

- Format > Indent list item (Alt->) and Outdent / remove bullet (Alt-<)
  move the current ordinary, single-paragraph list item by one level.
  Outdenting at level one turns only that item into a regular paragraph.
  Enter on an empty item outdents it, or exits the list at level one.
  Backspace at the start or Delete at the end joins adjacent simple items
  with identical paragraph styles; differing styles remain protected.
  All these operations are undoable, subject to existing structural limits.
  When outdenting a middle nested item, subsequent siblings become its
  children so text order is preserved. Complex wrappers, selected groups,
  and list IDs/continuation attributes are not modified by these commands.
  Numbered lists can restart when split; numbering fidelity is limited.
- Format > Clear direct formatting: remove automatic character styles
  from selected text, and automatic paragraph styles from fully selected
  paragraphs. With no selection, operate on the current paragraph.
  Follow automatic style parents to named styles or the default; retain
  named styles, headings and list structure. Refuse protected paragraphs
  or unresolved styles before making any visible changes. One undo step.
- File > Save recovery copy writes a separate, private ODT snapshot.
  Automatic snapshots run every 60 seconds when the document is dirty
  and has changed since the last snapshot, including during typing groups.
  Set ODDTEXT_AUTOSAVE_SECONDS to 0 to disable periodic snapshots, or to
  another interval in seconds (1–86400). Snapshots do not save or overwrite
  the original and preserve its other ZIP members. Normal save or explicit
  discard clears the session's recovery copy; abnormal exit leaves it.

#### Crash recovery

Run `oddtext --recoveries` to list private recovery copies and their
original paths, including copies from still-running sessions. Open the
reported recovery.odt normally and use Save As to a **new** filename.
Compare with the original before replacing it yourself. The recovery
files live in `$HOME/.oddtext-recovery/session-*/`; after successful
recovery you can remove the relevant session directory manually. No old
copy is restored or deleted automatically by a new editor session.
Recovery requires sufficient space, working zip/unzip, a private HOME
recovery directory, and an unchanged source package. If the source has
changed externally, an automatic snapshot may fail; the prior recovery
copy, if any, is retained. Sudden crashes can lose changes since the last
snapshot. The packaging operation is synchronous, so a large document
may briefly interrupt editing on slow hardware.

### Changes in 0.6.6

- Document and selection statistics now appear in a centred modal dialogue.
  Enter, Escape, Space or a click on OK dismisses it; the selection and
  editing position are retained. The dialogue adapts to terminal resizing.

### Changes in 0.6.5 — Phase 1 editing, second increment

- Enable the POSIX large-file ABI consistently, including directory reading
  and stat/lstat. On 32-bit systems this should avoid EOVERFLOW when NFS
  supplies inode numbers that do not fit the old directory-entry ABI.
  Rebuild all objects (`make clean && make`) when upgrading. File chooser
  sizes no longer truncate at 4 GiB on 32-bit systems.
- Edit > Canonicalize paragraphs (Alt-Z): merge adjacent nonempty, text-only
  spans with the same style, or with automatic text-style definitions that
  are lexically identical except for their style names. Applies to the
  current paragraph or complete paragraphs intersecting a selection (Ctrl-A
  for the document). Protected paragraphs, nested spans, comments, distinct
  properties, explicit breaks and unknown structures are left alone. No
  style definitions are deleted. One undoable structural operation; repeated
  invocation without further edits is a no-op.
- Ctrl-Up / Ctrl-Down (also View menu) navigate paragraph boundaries, where
  the terminal sends distinct modified-arrow sequences.

### Changes in 0.6.4 — Phase 1 editing, first increment

- Edit > Replace (Ctrl-G): Unicode literal replacement (case-sensitive by default), next
  from cursor (wrapping) or all in the document. Matches within one paragraph
  only. Mixed formatting paths and protected blocks are skipped and counted;
  replacements inherit the matching run's formatting. One undo operation,
  subject to the existing history budget.
- Ctrl-A selects visible document content; existing protections on destructive
  edits across XML containers still apply.
- View > Document statistics counts whitespace-delimited words, Unicode code
  points and projected paragraphs, for the document or current selection.
  Opaque objects and metadata are excluded; repeated table templates count once.

### Changes in 0.6.3

- Detect `ODFPY/` in `meta:generator` and recover internal literal newlines
  in its text nodes, including unbulleted lines and mixed lists. CRLF is
  treated as one break. Whitespace at text-node edges still folds normally.
  Other generators retain the narrower bullet-list workaround. Untouched
  paragraphs and metadata are preserved; edited paragraphs use proper ODF
  `text:line-break` elements.

### Changes in 0.6.2

- Recognise literal line feeds before U+2022 bullets in bullet-led paragraphs
  from noncanonical ODT generators. Ordinary XML whitespace still collapses.
  Untouched XML is preserved; an edited paragraph serialises the recovered
  breaks as standard `text:line-break` elements. This does not convert the
  paragraph into a structural ODF list.

### Changes in 0.6.1

- Menu highlight navigation redraws only the affected menu rows; the document is restored when switching or closing menus.
- Normal view uses compact list items and no synthetic gaps adjacent to explicit empty paragraphs. Sequence declarations remain invisible.
- Ordinary character edits rewrap only the affected nonempty paragraph; visible formatting resolution is cached per frame.
- Backspace or Delete on an empty simple list item removes it, with structural undo.
- Additional distinct Shift-arrow escape sequences are accepted; Alt-K remains the fallback on consoles that do not distinguish Shift-arrow.

A local, native-ODT word processor and structure inspector for character-cell
terminals. The design goal is not to simulate a desktop word processor.
It is to expose the OpenDocument structure and its formatting properties
honestly, even when a terminal cannot render the final printed appearance.

## Build

On a contemporary Debian/Ubuntu system:

    sudo apt install build-essential zip unzip
    make
    ./oddtext examples/demo.odt

To create a document:

    ./oddtext my-new-file.odt

The named file is not created until the first successful save. With no
argument, Alt-S opens the Save As file chooser. `make install` installs under
/usr/local/bin; override PREFIX or DESTDIR as desired.

Oddtext requires only libc and Info-ZIP's zip/unzip at runtime. No X11,
ncurses, Python, server, browser or LibreOffice dependency. VT100/xterm-style
escape sequences, termios and SIGWINCH provide the interface. It is intended
for a terminal of at least 80x25 characters.

### Legacy Linux

Portable C/POSIX, with GNU C89 as the default compiler dialect. Version 0.6
removes the Expat dependency entirely. On older x86 Linux, try

    make clean
    make CFLAGS='-O2 -march=i486'

The source builds in GNU89 mode on a modern compiler. The actual 486 and
Slackware 8.1 toolchain still need testing; GNU extensions and existing
system-header/POSIX compatibility requirements remain.

With a non-UTF-8 locale the display falls back to ASCII; Unicode data is
still retained in the document. Unicode grapheme clusters, bidi and exact
line-breaking are not implemented.

### Native XML reader (0.6)

The same self-contained scanner handles document loading, tree inspection,
diagnostics, partial recovery and validation before writing. It understands
UTF-8 XML 1.0, namespace scopes and qualified names, comments, CDATA,
processing instructions, predefined entities and numeric character references.
It checks matching tags, duplicate expanded attributes, UTF-8 validity and
XML character constraints. It decodes attribute values and text without
rewriting the underlying source: exact element and quote-interior byte ranges
are recorded as the scanner reads them.

This is intentionally a restricted, non-validating XML reader, not a
general-purpose XML implementation or ODF schema validator. DTDs, custom
entities, external entity resolution, XML 1.1 and non-UTF-8 encodings are
rejected. No external resources are opened by the XML reader. The original
XML byte stream is retained; indentation-only nodes outside supported mixed
text elements are omitted from the projection as before. Preview truncation
and limits protect the tree, not the source bytes.

Limits: 32 MiB per XML member; 250,000 tree nodes; 256 nested elements;
1,024 attributes on an element and 1,024 active namespace bindings;
4,096-byte names and namespace URIs; 1 MiB decoded attribute values
and text/comment/PI previews; 64 MiB cumulative decoded names, values and
attribute records per member. Oversized attributes are rejected rather than
silently truncated. Malformed input reports the first error with its byte
offset and line, and the diagnostic tree retains the successfully parsed
prefix. These are ceilings, not a guarantee that every maximum-sized file
will fit into 32 MiB RAM. The parser is new code, not independently audited.

## Three views of one document

### Ordinary document mode

Reflowing text, bold, italic, underline and basic alignment, keyboard
navigation, selection, find, undo/redo, multi-paragraph cut/copy/paste.
The clipboard is internal, not the desktop clipboard.

### Reveal Codes (View > Reveal Codes, Alt-R)

Live annotations in the editing view identify the paragraph/heading style,
effective font family, point size, weight, alignment and style transitions.
Runs are separated at span boundaries in this view rather than pretending
to be printable lines. Tabs and explicit line/paragraph boundaries become
visible. Switch Reveal off to return to ordinary editing.

### Formatting inspector (Format > Properties, Alt-P)

The selected paragraph or run is inspected using the same property resolver
as the ordinary rendered formatting. The three columns show a property,
its resolved value and the style supplying it. Default/unspecified and
unresolved properties are distinguished.

- Paragraph scope (P): edit the current or marked paragraphs locally. Its named style
  remains unchanged; a new automatic paragraph style is created. When the
  source is already an automatic style, its original XML subtree is copied
  and surgically altered instead of flattening or losing other properties.
- Character scope (Tab or C): edit the selected text or the current
  character run. With an empty paragraph this applies to subsequent typing.
- Shared scope (N): follow the current style to an editable named style
  in styles.xml, or to the paragraph default when there is no named base.
- Document default (D): edit the shared paragraph default, independently
  of the style at the cursor. Explicit overrides are not removed.
  Shared edits require confirmation and are undoable.
- Format > Alignment (Alt-M, A) changes the current or marked paragraphs directly;
  Format > Document default style (Alt-M, D) opens that property in shared
  default scope. Alignment is a four-choice picker (L/C/R/J).

Navigate with Up/Down, Home/End or PgUp/PgDn. A help panel explains the
selected property. Enter edits using a choice list or a text dialog; R removes
the selected override to inherit from the parent/default style;
Ctrl-U clears the text field, Esc returns. Examples: Arial, 24pt, #1356A0,
1cm, 120%. Font-face declarations are generated when needed.

Properties include font family, point size, weight, italic, underline, strikethrough, text position,
foreground/background colour, paragraph alignment, left/right margin,
first-line indent, before/after spacing, line height and break-before.
Colours, margins, point size and other properties are **stored and
inspectable, not necessarily visually rendered**. Relative percentage sizes
resolve against an available absolute base. Source styles are displayed.

### ODT structure view (View > ODT structure, Alt-T)

A collapsible namespace-aware XML tree of content.xml, styles.xml,
manifest.xml, meta.xml and settings.xml, plus other ZIP members. Unlike
the ordinary document projection, this view exposes nested XML in tables,
lists, images, styles, page layouts and other objects.

- Left/Right collapse/expand; Up/Down/PgUp/PgDn navigate.
- I inspects the selected element's attributes.
- Enter jumps from a body node or descendant to its containing paragraph
  or preserved object in the document view.
- E on a named paragraph/character style in styles.xml (or one of its
  descendants) opens the shared style property editor.
- Esc returns.

The source tree now stays in memory for the active structural revision.
The inspector indexes the current assembled document (including unsaved
text edits), with exact source offsets and projection mappings. N inserts a
body paragraph after the selected body paragraph, D deletes a simple body
paragraph after confirmation, and +/- swaps adjacent simple body paragraphs.
A displays the numbered attribute list (Esc returns to the prompt); enter a
number and the replacement value. Supported existing attributes include
paragraph style references, heading outline levels, selected automatic style
properties and page-layout dimensions/orientation in styles.xml. Unknown
attributes are displayed but not editable. Structural changes are undoable.

### Native lists (Alt-L)

Mark a range of adjacent paragraphs in the document body, a local section,
or a single table cell with Alt-K, then move to the final paragraph (the whole
paragraphs are included). Alt-L prompts for bullet or numbered list.
Without a mark, it wraps the current paragraph. This
creates real text:list, text:list-item and text:list-style elements, not
literal bullet or number characters. Enter splits a simple list item into
another item; Ctrl-J inserts a line break. Backspace or Delete in an empty
simple item removes that item (the last item becomes an ordinary paragraph
when safe). Complex items remain protected. Alt-L inside a simple list in a body, section or table cell offers to unwrap
it. Existing nested lists can be navigated and edited
where their paragraphs are supported. List numbers are a terminal
approximation; continue-numbering, list headers, custom numbering formats
and complex indentation operations are not fully implemented.

### Native tables (Alt-G)

Outside a table, Alt-G inserts a rectangular table after the current body
paragraph; enter a row and column count, e.g. 2 3. Imported Writer tables
are read directly from their native XML, including header rows, row/column
groups, merged cells, repeated rows/cells, and lists within cells. Cell
paragraphs are editable in document mode where safe and display
[row,column] prefixes; + denotes a spanning cell, * a repeated template.
The status bar reports span and repeat dimensions.

Alt-G inside a table opens a scrollable cell navigator. Arrow keys select
a logical cell (PgUp/PgDn jump a viewport); Enter jumps to its paragraph.
Selecting a covered position inside a merged cell jumps to its anchor.
The grid presents text previews, not the final printed table layout.
An exclamation mark denotes protected content; repeated coordinates are
read-only and are never expanded into duplicated XML nodes.

R inserts an empty row after a selected ordinary row, inheriting its row,
cell and first paragraph style references. D deletes an explicitly empty
regular row only (never the final row). Horizontal merged headings elsewhere
in the table do not prevent these row operations. Vertical spans, repeated
geometry, formula dependencies, and protected or irregular rows prevent
structural dimension changes. C/X inserts/deletes columns in simple explicit
rectangular tables only. Nonempty rows/columns cannot be deleted.

Numeric, formula, cached-value, protected and repeated cells can be viewed
but are read-only; they no longer make all neighbouring text cells opaque.
Malformed or unsupported structures remain protected. No-op saves retain
original merge, group, repeat, style and page-break markup.
Try the representative non-sensitive Writer-style file
examples/imported-table.odt.

### Outline (View > Outline, Alt-Y)

Navigate real text:h headings by outline level, independent of their font
size. Enter jumps to the selected heading. Left/Right folds/unfolds child
headings, while Home/End and PgUp/PgDn navigate the visible outline.
Use +/- to change one heading level (1-10), or P/D to promote/demote the
whole subtree without changing named styles. U/J moves a whole section
past its previous/next sibling when the XML ranges are safe to swap.
M marks the entire section in the main editor. Alt-8/Alt-9 jump directly
to the previous/next heading without opening the outline. Folding is
local to the outline; Alt-5 independently folds text in the main editor.
Alt-6 expands all body folds; Alt-7 toggles the optional outline pane.
Alt-3/4 navigate projected hyperlink and note references.

## Menus, keyboard and mouse

Version 0.5 is a user-interface release; 0.5.1 adds VT100 line drawing and a file chooser. The menu bar is always visible in
document mode, with underlined accelerators and a live list of configured
shortcuts. Left/Right moves between open menus, Up/Down selects an item,
Enter executes it, and Esc returns to the document. An underlined letter
inside a pull-down executes that item. Unavailable actions are dimmed;
active formatting, Reveal Codes and mouse support have check marks.
Use Alt-; to open the first menu, or click a menu heading.

| Menu | Default accelerator | Contents |
| --- | --- | --- |
| File | Alt-F | New, open, save, save as, quit |
| Edit | Alt-E | Undo/redo, selection, cut/copy/paste/delete, find/replace, canonicalize |
| Insert | Alt-N | Paragraph/item, soft break, tab, list, table |
| Format | Alt-M | Bold, italic, underline, styles, effective properties |
| View | Alt-V | Reveal Codes, ODT structure, outline, statistics, refresh, paragraph navigation, document start/end |
| Table | Alt-A | Cell navigator, guarded row and column operations |
| Options | Alt-O | Colour theme, line drawing, mouse support, reload preferences |
| Help | Alt-H | Usage, actual key bindings, about |

| Key | Action |
| --- | --- |
| Alt-S / Ctrl-S | Save |
| Alt-W | Save as |
| Alt-Q / Ctrl-Q | Quit |
| Ctrl-N / Ctrl-O | New / open existing document |
| Arrows, Home/End, PgUp/PgDn | Navigate |
| Ctrl-Left/Right | Word movement |
| Ctrl-Up/Down | Paragraph movement |
| Ctrl-Home/End | Start/end of document |
| Enter / Ctrl-J / Tab | Paragraph/item, soft break, literal tab |
| Backspace/Delete | Delete character / join compatible paragraphs |
| Alt-B / Alt-I / Alt-U | Bold / italic / underline |
| Alt-K / Ctrl-Space | Mark start, then move to select |
| Shift-arrows | Extend selection (where the terminal sends distinct codes) |
| Esc | Clear mark / typing override |
| Ctrl-C / Ctrl-X / Ctrl-V | Internal copy / cut / paste |
| Ctrl-Z / Ctrl-Y | Undo / redo |
| Ctrl-F / Alt-J | Find / find next (previous: Edit > Find previous) |
| Ctrl-G | Replace next / all |
| Ctrl-A | Select all |
| Alt-Z | Canonicalize current or selected paragraphs |
| Alt-R | Reveal Codes |
| Alt-D / Alt-P | Paragraph style / formatting inspector |
| Alt-T / Alt-Y | XML tree / outline |
| Alt-L | Create or unwrap list |
| Alt-> / Alt-< | Indent / outdent current simple list item |
| Alt-G | Table navigator (or insert table outside a table) |
| Ctrl-L | Full screen refresh |

Function-key aliases are still accepted where available but are not
required. Alt-O now opens Options, and outline is Alt-Y. Ctrl-arrow replaces
the previous Alt-B/Alt-F word movement. Tab inserts a document tab; Alt-I
is distinct from Tab. File > New/Open/Quit prompts before discarding
unsaved edits. The clipboard is cleared when switching documents because
the style references belong to the current document.

### User preferences

Create a fully commented starter file containing all action bindings:

    ./oddtext --default-config > ~/.oddtextrc

Edit it in any text editor; then use Options > Reload preferences without
restarting. Set ODDTEXT_CONFIG to use a different file. With no file,
the compiled defaults apply. To print the effective settings:

    ./oddtext --keybindings

Example partial configuration:

    # Colour scheme and mouse reporting
    theme = classic
    mouse = auto
    borders = auto
    # Replace all aliases for a single action
    bind.save = Alt-S, Ctrl-S
    bind.menu.file = Alt-F
    bind.outline = Ctrl-G
    bind.reveal = Alt-R
    bind.find-next = none

The complete template contains every global action identifier. A bind
replaces all previous shortcuts for that action; when two actions use the
same chord, the last explicit assignment wins. Use none to remove all
bindings. Invalid settings are ignored individually and the first error
is shown in the status line and Help > Key bindings. Modifier names and
key names are case-insensitive. Alt-letter, common Alt-punctuation,
Ctrl-letter, F1-F12, navigation keys and their supported modified forms
are recognised. Printable unmodified text and Esc cannot be rebound.
Terminal-equivalent chords (e.g. Ctrl-I and Tab) are necessarily the same
key. Dialog-local navigation and menu item mnemonics are fixed; global
bindings control entry into those views. A terminal/window manager may
intercept some shortcuts before Oddtext receives them.

Five ANSI palettes are supplied: classic (white on blue, cyan menus),
terminal (original terminal colours), light, amber and mono. Options >
Colour theme previews them live; Enter applies, Esc restores the previous
theme. Theme and mouse changes via the menus are session-only; set
theme and mouse in the preferences file to persist them.

### Line drawing

Menu, file dialog and table navigator borders use terminal-native line
drawing. In auto mode Oddtext sends DEC Special Graphics (ESC ( 0
to designate G0, ESC ( B to restore ASCII) on recognised VT100/xterm-like
terminals, including GNOME Terminal. A Linux console uses DEC graphics in
a non-UTF-8 locale and Unicode box drawing in a UTF-8 locale. Other TERM
values fall back to ASCII. This is purely display decoration; none of
these escape sequences enter the document.

Options > Line drawing previews and selects auto, vt100, unicode or ascii.
Set `borders = vt100` (or another mode) in the preferences file to
persist the selection. Unicode mode falls back to ASCII in non-Unicode
locales. If an unusual terminal renders the borders incorrectly, select
ASCII. There is still no curses dependency.

### File chooser

File > Open (Ctrl-O), File > Save As (Alt-W), and saving a new untitled
document open a bordered file chooser. It starts in the current document's
directory, or the working directory for an untitled document. Directories
are listed first, then regular .odt and .txt files (case-insensitive extension),
sorted alphabetically. File sizes are shown when there is room.

- Up/Down, PgUp/PgDn and Home/End navigate the list. Enter opens a file or
  enters a directory. Select `..` or use Left/Backspace to go up;
  Right enters the selected directory.
- Type a path directly, or Tab between the list and filename field.
  Absolute paths, paths relative to the displayed directory and
  `~/` paths are accepted. The name field supports Left/Right,
  Home/End, Backspace, Delete and Ctrl-U to clear.
- Alt-A shows all regular files (format validation still applies to Open).
  Alt-H toggles hidden entries. Ctrl-L refreshes the directory.
- Click entries to select; double-click to enter/open. Click the filename
  field to edit or the Open/Save and Cancel buttons. Esc cancels.
- Save As still deliberately refuses to overwrite a different existing
  file, and it does not create directories. The chooser keeps you in
  the dialog when such a target is entered. Final saves retain the
  existing atomic-write, original-change and symlink safeguards.

Browsing never changes Oddtext's process working directory. Directory
listings are bounded to 16,384 entries to limit memory on legacy machines;
a typed path can select an entry outside the listing. Only regular files
and directories are presented; the original ODT loader remains responsible
for checking the actual package.

### Mouse

Mouse reporting is auto-enabled on recognised xterm-compatible terminals,
including GNOME Terminal, rxvt, screen and tmux. Click the menu bar and
menu entries, click in the editing area to place the cursor, drag or
Shift-click to select, and use the wheel to move by three screen lines.
In the table navigator click cells to select, then click again or press
Enter to jump. Click rows in the outline, style picker, property inspector,
XML tree and theme picker to select them; keyboard commands still activate
their actions. The wheel navigates these views. Both SGR mouse coordinates
and older X10 reports are supported. The mouse toggle releases terminal
mouse reporting immediately to allow the terminal's own text selection.
Use mouse = on/off to override auto detection. Native Linux-console GPM
support, desktop clipboard integration and mouse interaction with text
input prompts are not implemented. All features remain usable by keyboard.

Cross-paragraph cut/copy/paste and deletion now support ordinary editable
paragraphs. Full inserted paragraphs carry their own styles; when merging
partial paragraphs, the receiving paragraph's style is retained at a
nonempty boundary. A cut spanning protected XML is refused. Paragraph
deletion retains the first paragraph's style; adjacent compatible
paragraphs may also be joined with Backspace or Delete.

## Diagnostic / recovery commands

These commands do not write to the input file. They do not require the
document to pass normal editor loading checks.

    ./oddtext --check example.odt
    ./oddtext --tree example.odt | less
    ./oddtext --xml example.odt styles.xml | less
    ./oddtext --recover-text damaged.odt > recovered.txt

- `--check`: ZIP CRC, first stored mimetype member, ODT MIME type,
  duplicate members, XML parsing, manifest/member discrepancies, common
  style/parent/font-face references and typical embedded-resource paths.
  Returns status 1 when findings are detected, 0 when none are detected.
  It is a targeted diagnostic, NOT a complete ODF schema validator.
- `--tree`: prints the XML hierarchy and ZIP member list, including partial
  trees and XML errors if parsing fails.
- `--xml`: writes an original standard XML member verbatim to stdout
  (content.xml, styles.xml, META-INF/manifest.xml, meta.xml, settings.xml).
- `--recover-text`: extracts text and paragraph/line/tab/space boundaries
  from content.xml, including the parseable prefix of malformed XML. Stops
  at the first parse error and returns nonzero for partial recovery. It
  cannot reconstruct a damaged ZIP central directory or arbitrary corrupted
  binary data. Does not attempt to repair or overwrite the input.

## Preservation and limitations

ODT is the native formatted save format; UTF-8 plain text is also supported. New ODT files are ODF 1.2 ZIP packages
with the stored mimetype first. Original content XML and other members
are retained. Unchanged blocks are copied verbatim; changes to paragraphs
are regenerated from the editing projection. Automatic style copies and
named style edits are lexical XML subtree changes preserving unrelated
attributes and children. A normal edit changes content.xml only; a named
style edit also changes styles.xml. All other members are retained.

The staged XML and ZIP entries are verified, then the destination is
atomically installed. Original external changes detected by stat cause
save to fail. Existing permissions are retained. Symlink destinations
and overwriting another file through Save As are refused.

Lists, imported tables (including most merged and grouped tables) and
unprotected local sections expose their paragraph leaves. Repeated and
typed cells are individually read-only; unsupported table structures and
embedded objects remain preserved. Writer soft page-breaks are derived
pagination hints: untouched paragraph and table-level markers retain their
exact original XML; editing a paragraph may discard its stale soft-break
markers, which Writer can regenerate. Empty styled spans support typing.
Direct inline hyperlinks, notes and images/frames retain exact XML while
adjacent ordinary text is editable (INLINE LOCK); other operations and
nested objects are guarded. Cross-container text joins (except adjacent
compatible simple list items) and multi-paragraph clipboard operations
crossing list items or table cells are refused. Paragraphs containing
unsupported inline elements (bookmarks, fields, etc.) are read-only.
Tracked-change documents
are read-only; signed documents are rejected for editing. The diagnostics
may still inspect these documents. Arbitrary tree editing and full schema
validation are not yet available. The style resolver covers supported properties and ordinary
paragraph/character inheritance, not conditional/class styles, full font
fallback or Asian/complex-script resolution. Native PostScript output now supports common paragraph formatting, pagination,
merged tables, page furniture, simple notes and embedded raster images, but
is not an exact ODF/Writer renderer. Complex typography remains outstanding.
Spelling uses an optional local word list rather than a complete language-aware proofing engine.

UTF-8 XML only. The XML member limit is 32 MiB; the tree index is bounded
at 250,000 nodes with per-text-preview limits and maximum depth 256.
Table geometry stores one descriptor per physical row/cell, with a
1,000,000 logical row/column limit; repeats do not inflate the document
projection or allocate a dense grid.
Large documents can use materially more memory than typical 486-era
documents. The active source tree is indexed at open; large documents therefore
need more memory than 0.2.
Undo groups consecutive typing and retains up to 32 snapshots with a
4 MiB budget per history. Named style versions use a separate 4 MiB XML
budget; structural source revisions use an 8 MiB cumulative XML budget.
Save and reopen if reached. DTDs are rejected. Encrypted ODTs
are not supported.

**Use copies of important documents while evaluating this release.**
The latest release has not undergone physical 486 verification or a
comprehensive Writer-rendered interoperability audit.
The included synthetic ODT and pseudo-terminal tests exercise the actual
editor and verify generated XML/ZIP members, not final Writer rendering.
The 0.4 release was additionally tested with a real 61-row Writer document containing merged headings, nested lists and
soft-page-breaks on a temporary copy; no-op save,
merged cell editing, styled row insertion and undo all passed preservation
checks. That private test document is not distributed.

## Tests and source

On a modern system:

    sudo apt install python3-pexpect
    make test

The tests use a real pseudo-terminal and inspect the saved ZIP/XML.
A development-only XML probe is also checked against Python's standard-library
Expat bindings for acceptance, namespace-expanded names, decoded values,
attribute order and lexical byte offsets. The suite includes generated and
mutated documents, malformed UTF-8, entity/DTD rejection, namespace errors,
resource limits and partial recovery. Neither the probe nor Python/Expat is
needed to build or run the main program.
See DESIGN.odt (edited with Oddtext itself) for the architecture and next steps.
HACKING.md is a source-reading guide, including ownership and revision conventions.

- oddtext.h, util.c: shared document model, buffers, UTF-8
- document.c: editing projection, byte-preserving content serializer
- format.c: property model, style and font resolution, mutations
- xmlparse.c: bounded native UTF-8 XML scanner and validator
- tree.c: namespace-aware tree, lexical patches, structural diagnostics
- structure.c: guarded native list/table/tree mutations
- table.c: sparse logical table geometry independent of structural mutations
- package.c: package I/O, checks, recovery and atomic saves
- editor.c: terminal UI, menus, selection, editing, clipboard, history and views
- ui.c, ui.h: command registry, keybinding parser and ANSI palette roles
- filelist.c, filelist.h: portable bounded directory listing and path handling
- examples/oddtextrc: full editable preferences template
- main.c: command-line entry point
- examples/demo.odt: demonstration made by Oddtext
- examples/imported-table.odt: synthetic Writer-style table/list document

On Linux virtual consoles, Shift-arrow may be indistinguishable from an ordinary arrow. Use Alt-K, Ctrl-Space or F4 to mark, then ordinary cursor movement; no console keymap changes are made.

- Phase 2: native numbered caption fields, chapter-relative sequence
  declarations, and number cross-references to sequences or named anchors.
  Existing unnumbered image captions remain supported.

- Phase 3: native figure/table indexes with protected refreshable caches,
  live paginated contents and caption indexes in PS/PDF, caption-text
  references, page references and total-page header/footer fields.

- Phase 4: native equal-width section columns, gap and flow properties,
  column-break rendering, section context in Reveal Codes, and multi-page
  column flow in PS/PDF with preserved complex imported styles.

- Phase 5: standalone native text frames, Writer interoperability fixes
  for outline element/mappings, resaved generated indexes and
  canonicalized column styles; optional Writer round-trip smoke tests
  and ODT feature coverage assessment.
