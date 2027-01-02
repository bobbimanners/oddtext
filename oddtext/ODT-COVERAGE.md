# Oddtext ODT coverage after Phase 5

This is a practical engineering-document coverage assessment, not a
claim of exhaustive ODF conformance. "Author" means through the native
editor (not solely the XML inspector); "render" means Oddtext's own
PostScript/PDF pipeline, not Writer. Unsupported source structures are
conservatively retained where possible. Never infer that a structure can
be edited simply because it can be opened or printed.

| Area | Author/edit | Native render | Important limitations |
|---|---|---|---|
| Paragraphs, spans, named styles, inheritance, direct formatting | Yes | Yes | Complex imported styles and font substitutions; Unicode print repertoire narrower than ODT |
| Heading levels, legal outline numbering | Yes, 1–10 | Yes | Native outline style and named heading mapping; unusual imported numbering remains protected |
| Bullets and numbered lists | Yes, nested, continue/restart | Yes | Complex foreign list structures and custom numbering formats |
| Tables | Yes, cells, rows/columns, merging, dimensions, styles | Yes, common grids, spanning and repeating headers | Repeated/oversized/complex layouts may be protected or flattened in print |
| Images | Insert/resize/replace/delete standalone PNG/JPEG, packaged members | Yes, standalone images | Floating/inline images, wrapping, rotation, other formats and complex graphic styles |
| Simple text frames | Insert/edit standalone as-character frames | Plain text and rectangular space | One plain paragraph, no graphical border/fill editing, floating/wrapped/linked frames protected |
| Sections and columns | Yes, 1–4 equal columns, gap, flow and column breaks | Simple paragraph sections | Approximate balancing; unequal/nested/mixed-object columns, master-page columns protected |
| Bookmarks and named anchors | Point bookmarks, navigation, guarded deletion | Invisible markers | Range bookmarks/reference marks are not authorable as ranges |
| Named sequence counters | Declare, insert, chapter reset level, separator | Cached native value | Simple increment formulas only; no rename/merge/delete workflow |
| Figure/table/equation captions | Native sequence fields and standalone figure/table placement | Yes | Equations themselves not authored; association of imported floating captions may be complex |
| Cross-references | Sequence number, caption text, chapter and page references | Yes, simple targets | Range text, relative references, arbitrary imported formats; page references resolve during pagination |
| ToC, LoF, LoT | Native generated sources and protected refreshable caches | Live entries and page numbers | Foreign templates and source formats not generally editable; terminal caches unpaginated |
| Headers/footers and page setup | Simple shared master paragraph, geometry, live page and page count | Yes, simple furniture | Multiple masters, alternating pages and complex header/footer layouts approximated |
| Metadata and document fields | Title, subject, creator, filename, word count, date/time | Cached values | Other statistics, variables, formulas, chapter running fields, fixed/custom field formats |
| Hyperlinks, notes | Simple links, footnotes/endnotes | Common notes; hyperlink text | Rich note editing, note layout, complex links; some footnotes fall back to endnotes |
| Equations / MathML, drawings, charts, OLE objects | No | Placeholder/omission | Preserve original package and source when safe, no native object editing |
| Tracked changes | Read-only protection | Approximation | No accept/reject or review UI |
| Annotations/comments, mail merge, forms, macros | No dedicated authoring | Generally not rendered | Preserve original source when safe; not a project priority |

## Real LibreOffice checks

Phase 5 adds an optional `make test-interop` target. It requires
LibreOffice/soffice and pdftotext in the **test environment only**.
The tests create disposable documents, use an isolated Writer profile,
and check actual PDF text and the Writer-normalized ODT. They cover:

- Legal numbering, chapter resets, forward sequence and chapter
  references, native index caches, and Page X of Y.
- PNG package members, a plain text frame and equal-width columns.
- Writer-resaved documents reopened and rendered in Oddtext; edit the
  normalized section/frame, save and render again in Writer.
- Writer's renaming of sequence identifiers: references still target
  the correct sequence, rather than depending on the old identifier.

This exposed three concrete defects: the outline-level element name
from earlier phases was not accepted by Writer, the terminal treated
Writer-resaved index caches as opaque after Writer removed comments,
and Writer's explicit equal-column style was rejected as complex.
Phase 5 corrects those cases. If an existing document was numbered
using phases 1–4, open **Format > Document numbering**, select the
existing level and accept (or deliberately reapply a preset) and save.
The manager migrates legacy outline-level element names and supplies
missing conventional outline style mappings without resetting other
level choices. Existing correct mappings are left intact.
Regenerating a Writer-resaved index cache requires confirmation and
does not replace its source or named styles.

These checks are not formal schema validation, pixel equivalence,
a compatibility claim for every Writer version, or testing on a 486.
MS Word ODT import/export remains untested.

## Recommended next steps

1. **P0 – real-document round trips.** Build a small corpus of disposable
   copies of actual specs, minutes and reports from Writer (and Word if
   available). Check no-op save and normal editing, all package members,
   bookmarks/counter identities across copy/paste, chapter movement,
   undo/redo, and Writer recalculation. Fix defects as discovered.
2. **P1 – structured-authoring polish.** One explicit update-all-fields
   and indexes action; better counter manager (last value, reset level,
   rename/merge/delete with referential-integrity checks); range
   bookmarks and more reference formats; clearer heading/style mapping.
3. **P1 – practical layout.** More flexible image/frame anchors,
   inline/floating objects and wrapping; page style/master selection,
   different first/even/odd page headers, chapter running headers;
   mixed-object multi-column sections.
4. **P2 – review/collaboration.** Comments/annotations and basic
   tracked-change accept/reject are worthwhile if real work requires
   them. Maintain read-only protection in the meantime.
5. **Defer** MathML editor, arbitrary OLE, drawing tools, scripting,
   forms, mail merge and advanced typography until there is real demand.
   Preservation is preferable to expanding Oddtext into a GUI suite.

The design goal remains a fast, structure-first native ODT editor and
a reasonable independent print renderer, not a WYSIWYG clone.
