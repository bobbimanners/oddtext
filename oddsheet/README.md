# Oddsheet

**A native OpenDocument spreadsheet for the terminal.**

Oddsheet is a small, fast, keyboard-first spreadsheet for budgets, calculations,
record keeping and everyday data analysis. It edits OpenDocument Spreadsheet
(`.ods`) workbooks directly, rather than translating them into a private file
format. It is the spreadsheet companion to [Oddtext](../oddtext/README.md)
in the [Oddoffice](../README.md) suite.

- Multiple worksheets, sparse cell storage, range selection, frozen panes and
  keyboard or mouse navigation.
- Native formulas with relative, absolute and explicit cross-sheet references;
  178 implemented functions covering mathematics, statistics, text, dates,
  lookups, finance and database calculations.
- Named cell styles with inheritance, number formats, text emphasis, colours,
  borders, wrapping, row heights, column widths and merged cells.
- Undo/redo, cut/copy/paste, fill operations and a private shared clipboard
  between Oddsheet instances.
- Stable multi-key sorting, value and criteria filters, and simple native
  OpenDocument database filters.
- CSV import and export, native page setup, PostScript and PDF export,
  printing and external print preview.
- Recovery copies, programmable key bindings, colour themes and configurable
  line drawing.

## A little manifesto

Your spreadsheets belong to you. You should be able to open an ordinary ODS file,
make useful changes and save it without a graphical desktop, a proprietary
format or a network service. The workbook itself is the source of truth; the
terminal shows a working representation of it.

Oddsheet favours predictable behaviour, responsive editing and maintainable
native documents. It conservatively preserves unfamiliar structures and
refuses edits it cannot safely perform. It is not trying to reproduce every
feature of a graphical spreadsheet.

*Won't be big and professional like GNU.*

## Where does it run?

Linux, with the 32-bit 486 running Slackware 8.1 as a particular target,
as well as modern 64-bit systems. Written in portable GNU89 C, Oddsheet
works on a Linux console, in a terminal emulator or over SSH. An 80×25
ANSI terminal is a good starting point. There are no linked-library
dependencies beyond libc and libm: no curses, XML library, GUI toolkit or
language runtime.

ODS packaging uses the standard `zip` and `unzip` utilities.
Ghostscript (`ps2pdf`), a PostScript viewer such as `gv`, and a print spooler
are optional.

## Build and install

On Debian or Ubuntu, for example:

```sh
sudo apt install build-essential zip unzip
git clone https://github.com/bobbimanners/oddoffice.git
cd oddoffice/oddsheet
make
./oddsheet budget.ods
sudo make install
```

Installation defaults to `/usr/local/bin` (override `PREFIX` if desired).
You can also build from the repository root with `make oddsheet`.

## Getting started

Run `oddsheet workbook.ods` to open or create a workbook, or simply
`oddsheet` to start with an untitled one. Nothing is written until you save.

Use arrow keys to move, type to replace a cell, or press **F2** to edit its
existing input. Enter commits the edit and Esc cancels it. Type a number,
ordinary text or a formula beginning with `=`. Prefix a text value with a
single apostrophe to preserve leading zeros.

| Key | Action |
| --- | --- |
| Alt-F / Alt-E / Alt-M | File, Edit and Format menus |
| Alt-N / Alt-V / Alt-A | Insert, View and Sheet menus |
| Alt-O / Alt-H / F1 | Options, Help and the integrated guide |
| Ctrl-N / Ctrl-O / Ctrl-S | New workbook, Open, Save |
| Alt-W / F8 | Save as |
| Alt-K / Ctrl-K / F4 | Mark a selection; move to extend it |
| Alt-R / Ctrl-Space | Select whole rows / columns |
| Ctrl-A | Select used rectangle |
| Ctrl-C / Ctrl-X / Ctrl-V | Copy values, Cut, Paste |
| Ctrl-Z / Ctrl-Y | Undo / Redo |
| Ctrl-F / Alt-J | Find / Find next |
| PgUp / PgDn / Alt-Y | Previous, next or choose worksheet |
| Ctrl-G | Go to cell |
| Alt-P / Alt-D | Cell properties / Cell Style |
| Ctrl-P | Export PostScript |
| Ctrl-L / Alt-Q | Refresh / Quit |

Menu mnemonics and shortcuts are shown on screen. To customise them, generate
a preferences file (back up an existing file first):

```sh
oddsheet --default-config > ~/.oddsheetrc
```

The Options menu previews themes and line drawing styles. Autosave creates
private recovery copies rather than overwriting your original workbook.
Help > Key bindings shows the currently configured shortcuts.

Set `column_char_points = 6` in `~/.oddsheetrc` to control the conversion
between physical ODS column widths and terminal character counts. Values
from 3 to 12 (including fractions) are accepted; smaller values give wider
columns on screen. Set 7 for the previous behaviour. Existing ODS widths
are preserved unless explicitly resized, and printing uses physical widths.

## Interactive formatting

The Format menu groups emphasis, font family and size, and rich text commands
at the top. Number format offers General (automatic precision), Number, Currency, Percentage and Date, and a decimal-place picker with
examples; Colour offers a text/background palette with approximate terminal
swatches, custom RGB and transparent background. Alignment is a picker.
Cell Properties and named-style properties show available effective values
with their sources: override (local automatic cell style), local (named-style
editor), inherited (another style), or default. Select a property to set an
explicit value, inherit (remove the local attribute), or leave it unchanged.
Selecting OK commits the staged changes together; Cancel changes nothing.
Selections of up to 256 cells show mixed values or mixed sources where
properties differ. Larger selections are marked unchecked to avoid costly
scans. Changes still apply to the entire selection. Inherit previews the
resulting value before OK. Automatic style IDs are omitted from override labels. Number format shows the category and precision
where available. The CLI also accepts `inherit=font`, `inherit=size`,
`inherit=weight`, `inherit=slant`, `inherit=underline`, `inherit=align`,
`inherit=vertical`, `inherit=wrap`, `inherit=border`, `inherit=fg`, `inherit=bg`
and `inherit=number` with `--format` or `--edit-style`. Inherit removes the
local property rather than imposing a default or opposite value.
Format text span highlights a character range. Move with arrows, extend with Shift-arrows or Space mark mode, Ctrl-A selects all, Enter chooses emphasis, font family, size or text colour. Escape cancels. Font family and size are stored natively in ODF; a terminal
cannot render arbitrary fonts or sizes within a cell. Number formats are
limited to General, number, CAD currency, percentage and ISO date styles. General resets number display without changing the value or other formatting; it can override an inherited number format. The CLI accepts --format A1 general.

## Formulas and scripting

For example:

```text
=A1*B1
=SUM(B2:B12)
=IF(A1>0;ROUND(A1/3;2);0)
=SUMIF(A2:A20;"Food";B2:B20)
=VLOOKUP("Electricity";A2:B20;2;0)
```

Formula results appear in the grid; the input bar shows the underlying formula.
Use Sheet > Recalculate (Ctrl-R) to invalidate cached results throughout the
workbook and refresh the displayed values without changing the document.
A tilde (`~`) beside a result indicates an unsupported or stale cached
calculation. Recalculate such a workbook in Calc before relying on the result.

Batch mode uses the same native workbook model:

```sh
oddsheet demo.ods \
  --set A1 Item --set B1 Cost \
  --set A2 Electricity --set B2 85 \
  --set A3 Internet --set B3 70 \
  --set A4 Total --set B4 '=SUM(B2:B3)' \
  --get B4 --save
```

This prints 155 and saves an ordinary ODS workbook. Batch commands are
executed left to right; changes are saved only with `--save` or `--save-as`.
The user guide documents the complete command and function reference.

## Interoperability and scope

Oddsheet is an editor for native ODS workbooks, not a complete Calc replacement.
Ordinary formulas, cell styles and workbook structures are supported, but
complex imported documents may contain features Oddsheet cannot safely edit
or recalculate. Work on a copy of important files, especially when they rely
on advanced Calc features.

There is no macro engine, chart editor, pivot-table editor, full array formula
engine, external workbook evaluation or complete Calc conditional-formatting
and data-analysis suite. There is no XLS/XLSX import or export. ODS is the
native format; CSV is for exchanging values.

The implemented function library and data tools have bounded ranges and
operation limits. The renderer approximates some imported number formats,
rich text, complex merges and page furniture. See the manual for the complete
supported-function list, known limitations and a feature-level comparison
with Calc.

## Documentation

- **[User Manual](Oddsheet-Users-Guide.odt)** — everyday use, workbook structure,
  formulas, formatting, data tools, printing, recovery, configuration and
  the full menu, command-line and function reference.
- [Oddoffice](../README.md) — suite overview, manifesto and build instructions.
- [Oddtext](../oddtext/README.md) — the sister word processor.

For bugs and feature requests, please use
[GitHub Issues](https://github.com/bobbimanners/oddoffice/issues).
Include the release, terminal, operating system, steps to reproduce and,
where possible, a small non-sensitive ODS example.

## Repository layout

Oddsheet is independently buildable and does not require Oddtext at runtime.
Shared OpenDocument and terminal utilities are in `../common`.
The source distinguishes the sparse native workbook model, formula parser
and evaluator, additional functions, styles, package I/O, printing, recovery
and terminal interface.

Run `make test` here for the Oddsheet regression suite (Python 3 and pexpect
are required); run it at the repository root to test both applications and
the shared XML parser.

**Bobbi + GPT6.2**

### Formatting properties

Format > Cell Properties opens a multi-property editor for the current cell or selected range.
Select fields, stage changes and choose OK to apply them together in one undo
step. Cancel leaves the workbook untouched. Unchanged fields retain their
existing formatting and inheritance. Font family and Font size use the same common presets
as Oddtext and accept custom values. Format > Manage Styles > Edit properties uses the same
chooser for shared style definitions. A pip (asterisk on non-Unicode terminals) beside Bold, Italic,
Underline or Wrap text reflects the active cell. Font family and size are
stored in ODS; the terminal itself remains monospaced. The native printing
engine maps families to standard PostScript fonts. The CLI accepts `font=Courier New`
and `size=12pt` (quote arguments containing spaces).

Format > Cell Style selects an existing named style, highlighting the active cell’s named ancestor. Applying replaces the explicit style and local overrides. Manage Styles shows a scrollable list of definitions and their parents, with N (new), E/Enter (edit), R (rename), D (duplicate), P (parent), X (delete unused) and Esc (close). Operations return to the manager. Mouse clicks select rows and actions. Parent selection offers a default-parent option. The status line shows the named ancestor and whether an automatic style is present.

### Guided data operations

Select a rectangle before sorting or filtering. Sort range offers actual column letters, ascending or descending order, up to eight distinct keys, and a heading-row choice. Filter selection offers up to eight AND or OR criteria with column and comparison pickers. Native ODF filter uses the same column and comparison pickers plus a text/number choice; it still stores one criterion. CSV import and export offer a delimiter picker (comma, semicolon or tab). Escape cancels before applying changes.

### Interactive editing and output (0.9pl16)

While editing a cell, press F1 to browse all 178 recognised formula functions, with argument signatures. Enter a name prefix (or leave it blank), choose a function and fill in its arguments between the inserted parentheses. Escape cancels without changing the edit. Semicolons separate arguments.

Find offers stored cell text or raw formula source, with case-sensitive or case-insensitive matching. If a range is selected, choose the active sheet or that range. Find Next and Find Previous wrap within the search scope. Replace works on ordinary text only, in the current cell or all matching cells in scope (up to 256 cells per undoable operation); it does not rewrite formula source, numeric cells or rich text. Case-insensitive matching is principally ASCII-oriented.

CSV import previews ten parsed records and up to five columns before importing; choose Change delimiter to try a different separator. Preview uses the actual importer in a temporary in-memory workbook, then the import reads the file again. The preview is abbreviated, not an exact full-file view. Large CSVs may be slow on a 486.

Page setup is a revisitable properties editor with paper-size and orientation pickers, editable margins and scale, and a grid/headings picker. Apply commits the staged changes; Cancel leaves the workbook untouched. Print, preview, and PostScript/PDF export offer saved settings, fit to page, or custom output options. Existing CLI commands are unchanged. Column width offers fitting to content (bounded to 3–200 characters) or explicit width. Row height offers automatic height or a fixed line count. Both dimension commands apply to the active row or column.

### Style performance and profiling

The XML trees remain authoritative. A bounded hash index locates named and
default styles in their original document order; disposable caches remember
effective properties (including missing ones), terminal cell style projections
and number-format definitions. All caches are invalidated lazily on the next
lookup after XML tree construction or destruction, including after edits,
undo/redo and reload. Large style collections and unusually long names fall
back to the original lookup routines rather than losing formatting.

Set `ODDSHEET_NOCACHE=1` before launch to disable all these caches without
recompiling. Compare the same workbook and sequence of movements with and
without this setting using `ODDSHEET_PROFILE=/tmp/oddsheet.log`. The additional
redraw counters are `prop_hit`, `cell_style_hit`, `data_probe`, `data_hit` and
`cache_reset`; the original `style_probe` counts remain available. Profiling
records aggregate timings and counts, not spreadsheet contents.

On a modern test machine, `python3 tests/benchmark_style_cache.py` runs a
synthetic formatted workbook in a pseudo-terminal and compares warm redraws
with and without caching. It requires Python 3 and pexpect for the test only.
The timings depend on hardware; the regression assertions check rendering
and operation counts, not elapsed time.

### Exchanging tables with Oddtext

Copy a selected range normally to transfer displayed values, or use Edit >
Copy formatted cells to transfer common cell styles as well. Ctrl-V in an
ordinary Oddtext body paragraph inserts a native document table. In Oddtext,
Table > Copy table copies a simple rectangular table back to the shared file
clipboard; paste at the top-left destination cell in Oddsheet. Document
contents are imported as literal text. The exchange supports up to 256 cells,
without merged cells, row/column dimensions or mixed inline formatting.

Ordinary Paste respects types supplied by Oddoffice spreadsheet packets;
untyped clipboard text (including external applications) is literal.
Edit > Paste as text always uses literal displayed text and discards styles.
Edit > Paste and infer types explicitly recognises numbers and ISO dates
from clipboard text, without treating formula-like text as formulas.
The latter action can be bound using `bind.paste-infer-types` in .oddsheetrc.

View > Define database range stores a named ODF database range with an optional header. View > Select database range selects its rectangle by name on the current sheet. Batch: --define-database NAME RANGE header|noheader. Existing names are protected; native filters still conservatively refuse sheets containing separate database definitions.
