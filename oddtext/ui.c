#include "../common/suite.h"
/* Command definitions, key bindings, terminal themes and configuration. */
#include "oddtext.h"
#include "ui.h"
#include "officeclip.h"
#include <ctype.h>
#include <errno.h>
const char *menu_names[M_COUNT] = {"File", "Edit", "Insert", "Format", "View", "Table", "Options", "Help"};
const char menu_mnemonics[M_COUNT] = {'f', 'e', 'n', 'm', 'v', 'a', 'o', 'h'};
#define C(id,label,keys,menu,mn) {id,label,keys,menu,mn}
const Command commands[A_COUNT] = {
    C("none", "", "", -1, 0),
    C("new", "New", "Ctrl-N", M_FILE, 'n'),
    C("open", "Open...", "Ctrl-O", M_FILE, 'o'),
    C("save", "Save", "Alt-S, Ctrl-S, F2", M_FILE, 's'),
    C("save-as", "Save as...", "Alt-W, F8", M_FILE, 'a'),
    C("quit", "Quit", "Alt-Q", M_FILE, 'q'),
    C("undo", "Undo", "Ctrl-Z, F5", M_EDIT, 'u'),
    C("redo", "Redo", "Ctrl-Y", M_EDIT, 'r'),
    C("mark", "Mark selection", "Alt-K, Ctrl-Space, F4", M_EDIT, 'm'),
    C("clear-mark", "Clear selection", "", M_EDIT, 'l'),
    C("cut", "Cut", "Ctrl-X, Alt-X", M_EDIT, 't'),
    C("copy", "Copy", "Ctrl-C, Alt-C", M_EDIT, 'c'),
    C("paste", "Paste", "Ctrl-V", M_EDIT, 'p'),
    C("find", "Find...", "Ctrl-F, F3", M_EDIT, 'f'),
    C("find-next", "Find next", "Alt-J, F6", M_EDIT, 'n'),
    C("replace", "Replace...", "Ctrl-G", M_EDIT, 'e'),
    C("select-all", "Select all", "Ctrl-A", M_EDIT, 'a'),
    C("statistics", "Document statistics", "", M_VIEW, 'd'),
    C("paragraph", "New paragraph / item", "Enter", M_INSERT, 'p'),
    C("line-break", "Soft line break", "Ctrl-J", M_INSERT, 'b'),
    C("tab", "Tab character", "Tab", M_INSERT, 't'),
    C("list", "Bullets / numbering...", "Alt-L", M_INSERT, 'l'),
    C("insert-table", "Table...", "", M_INSERT, 'a'),
    C("bold", "Bold", "Alt-B, Ctrl-B", M_FORMAT, 'b'),
    C("italic", "Italic", "Alt-I", M_FORMAT, 'i'),
    C("underline", "Underline", "Alt-U, Ctrl-U", M_FORMAT, 'u'),
    C("style", "Paragraph style...", "Alt-D, F9", M_FORMAT, 's'),
    C("properties", "Properties...", "Alt-P, F11", M_FORMAT, 'p'),
    C("reveal", "Reveal Codes", "Alt-R, Ctrl-R, F7", M_VIEW, 'r'),
    C("tree", "ODT structure...", "Alt-T, F12", M_VIEW, 't'),
    C("outline", "Outline...", "Alt-Y", M_VIEW, 'o'),
    C("redraw", "Refresh screen", "Ctrl-L", M_VIEW, 'f'),
    C("table-grid", "Table navigator...", "Alt-G", M_TABLE, 'n'),
    C("add-row", "Add row", "", M_TABLE, 'r'),
    C("delete-row", "Delete empty row", "", M_TABLE, 'd'),
    C("add-column", "Add column", "", M_TABLE, 'c'),
    C("delete-column", "Delete empty column", "", M_TABLE, 'e'),
    C("theme", "Colour theme...", "", M_OPTIONS, 't'),
    C("borders", "Line drawing...", "", M_OPTIONS, 'l'),
    C("mouse", "Mouse support", "", M_OPTIONS, 'm'),
    C("reload-config", "Reload preferences", "", M_OPTIONS, 'r'),
    C("help", "Using Oddtext", "Alt-?, F1", M_HELP, 'u'),
    C("keybindings", "Key bindings...", "", M_HELP, 'k'),
    C("about", "About Oddtext", "", M_HELP, 'a'),
    C("menu.file", "File menu", "Alt-F", -1, 0),
    C("menu.edit", "Edit menu", "Alt-E", -1, 0),
    C("menu.insert", "Insert menu", "Alt-N", -1, 0),
    C("menu.format", "Format menu", "Alt-M", -1, 0),
    C("menu.view", "View menu", "Alt-V", -1, 0),
    C("menu.table", "Table menu", "Alt-A", -1, 0),
    C("menu.options", "Options menu", "Alt-O", -1, 0),
    C("menu.help", "Help menu", "Alt-H", -1, 0),
    C("menu", "Menu bar", "Alt-;, F10", -1, 0),
    C("left", "Cursor left", "Left", -1, 0),
    C("right", "Cursor right", "Right", -1, 0),
    C("up", "Cursor up", "Up", -1, 0),
    C("down", "Cursor down", "Down", -1, 0),
    C("home", "Start of line", "Home", -1, 0),
    C("end", "End of line", "End", -1, 0),
    C("page-up", "Page up", "PgUp", -1, 0),
    C("page-down", "Page down", "PgDn", -1, 0),
    C("doc-home", "Start of document", "Ctrl-Home", M_VIEW, 's'),
    C("doc-end", "End of document", "Ctrl-End", M_VIEW, 'e'),
    C("word-left", "Previous word", "Ctrl-Left", -1, 0),
    C("word-right", "Next word", "Ctrl-Right", -1, 0),
    C("select-left", "Select left", "Shift-Left", -1, 0),
    C("select-right", "Select right", "Shift-Right", -1, 0),
    C("select-up", "Select up", "Shift-Up", -1, 0),
    C("select-down", "Select down", "Shift-Down", -1, 0),
    C("backspace", "Backspace", "Backspace, Ctrl-H", -1, 0),
    C("delete", "Delete", "Delete", M_EDIT, 'd'),
    C("canonicalize", "Canonicalize paragraphs", "Alt-Z", M_EDIT, 'z'),
    C("paragraph-prev", "Previous paragraph", "Ctrl-Up", M_VIEW, 'p'),
    C("paragraph-next", "Next paragraph", "Ctrl-Down", M_VIEW, 'n'),
    C("list-indent", "Indent list item", "Alt->", M_FORMAT, '>'),
    C("list-outdent", "Outdent / remove bullet", "Alt-<", M_FORMAT, '<'),
    C("clear-format", "Clear direct formatting", "", M_FORMAT, 'c'),
    C("recovery", "Save recovery copy", "", M_FILE, 'r'),
    C("named-styles", "Named styles...", "Alt-=", M_FORMAT, 'n'),
    C("heading-level", "Heading level...", "Alt-0", M_FORMAT, 'h'),
    C("join-lists", "Join lists", "", M_FORMAT, 'j'),
    C("page-break", "Page break before", "", M_INSERT, 'g'),
    C("hyperlink", "Hyperlink...", "", M_INSERT, 'h'),
    C("section", "Section...", "", M_INSERT, 's'),
    C("footnote", "Footnote...", "", M_INSERT, 'f'),
    C("endnote", "Endnote...", "", M_INSERT, 'e'),
    C("metadata", "Document metadata...", "", M_FILE, 'm'),
    C("contents", "Contents / refresh...", "", M_INSERT, 'c'),
    C("header", "Page header...", "", M_INSERT, 'i'),
    C("footer", "Page footer...", "", M_INSERT, 'o'),
    C("heading-prev", "Previous heading", "Alt-8", M_VIEW, 'h'),
    C("heading-next", "Next heading", "Alt-9", M_VIEW, 'g'),
    C("body-fold", "Fold / expand section", "Alt-5", M_VIEW, '5'),
    C("unfold-all", "Expand all sections", "Alt-6", M_VIEW, '6'),
    C("outline-pane", "Outline pane", "Alt-7", M_VIEW, '7'),
    C("reference-prev", "Previous reference", "Alt-3", M_VIEW, '3'),
    C("reference-next", "Next reference", "Alt-4", M_VIEW, '4'),
    C("postscript", "Export PostScript...", "", M_FILE, 'p'),
    C("alignment", "Alignment...", "", M_FORMAT, 'a'),
    C("default-style", "Document default style...", "", M_FORMAT, 'd'),
    C("print", "Print...", "", M_FILE, 't'),
    C("preview", "Print preview", "", M_FILE, 'v'),
    C("pdf", "Export PDF...", "", M_FILE, 'e'),
    C("page-setup", "Page setup...", "", M_FILE, 'g'),
    C("html", "Export HTML...", "", M_FILE, 'h'),
    C("markdown", "Export Markdown...", "", M_FILE, 'k'),
    C("diagnostics", "Formatting diagnostics...", "", M_VIEW, 'i'),
    C("spell-check", "Spell check...", "", M_EDIT, 's'),
    C("copy-shared", "Copy (legacy binding)", "", M_EDIT, 'b'),
    C("paste-shared", "Paste (legacy binding)", "", M_EDIT, 'h'),
    C("paste-as-text", "Paste as text", "", M_EDIT, 'i'),
    C("clear-clipboard", "Clear clipboard", "", M_EDIT, 'o'),
    C("cut-shared", "Cut (legacy binding)", "", M_EDIT, 'j'),
    C("merge-cells", "Merge cells...", "", M_TABLE, 'm'),
    C("split-cell", "Split merged cell", "", M_TABLE, 's'),
    C("table-format", "Table formatting...", "", M_TABLE, 'f'),
    C("picture", "Picture...", "", M_INSERT, 'm'),
    C("font", "Font family...", "", M_FORMAT, 'f'),
    C("font-size", "Font size...", "", M_FORMAT, 'z'),
    C("strikethrough", "Strikethrough", "", M_FORMAT, 'k'),
    C("superscript", "Superscript", "", M_FORMAT, 'r'),
    C("subscript", "Subscript", "", M_FORMAT, 't'),
    C("special-character", "Special character...", "", M_INSERT, 'r'),
    C("list-numbering", "List numbering...", "", M_FORMAT, 'l'),
    C("figure-caption", "Figure caption...", "", M_INSERT, 'u'),
    C("find-previous", "Find previous", "", M_EDIT, 'v'),
    C("text-editor-view", "Text editor view", "", M_VIEW, 'w'),
    C("copy-table", "Copy table", "", M_TABLE, 'o'),
    C("delete-table", "Delete table...", "", M_TABLE, 't'),
    C("expand-objects", "Expand embedded objects", "", M_VIEW, 'e'),
    C("document-numbering", "Document numbering...", "", M_FORMAT, 'o'),
    C("insert-bookmark", "Bookmark...", "", M_INSERT, 'k'),
    C("bookmarks", "Bookmarks...", "", M_VIEW, 'b'),
    C("insert-field", "Document field...", "", M_INSERT, 'd'),
    C("counters", "Named counters...", "", M_FORMAT, 'q'),
    C("insert-counter", "Counter field...", "", M_INSERT, 'v'),
    C("update-fields", "Update fields/indexes", "", M_EDIT, 'w'),
    C("numbered-caption", "Numbered caption...", "", M_INSERT, 'n'),
    C("cross-reference", "Cross-reference...", "", M_INSERT, 'x'),
    C("list-figures", "List of figures / refresh", "", M_INSERT, 'y'),
    C("list-tables", "List of tables / refresh", "", M_INSERT, 'z'),
    C("page-reference", "Page reference...", "", M_INSERT, 'j'),
    C("caption-reference", "Caption/range text reference...", "", M_INSERT, 'w'),
    C("section-columns", "Section columns...", "", M_FORMAT, 'm'),
    C("text-frame", "Text frame...", "", M_INSERT, 'q')
};
typedef struct {
    int key;
    const char *name;
} KeyName;
static const KeyName names[] = {
    {K_LEFT, "Left"},
    {K_RIGHT, "Right"},
    {K_UP, "Up"},
    {K_DOWN, "Down"},
    {K_HOME, "Home"},
    {K_END, "End"},
    {K_PGUP, "PgUp"},
    {K_PGDN, "PgDn"},
    {K_DEL, "Delete"},
    {K_DOC_HOME, "Ctrl-Home"},
    {K_DOC_END, "Ctrl-End"},
    {K_WORDL, "Ctrl-Left"},
    {K_WORDR, "Ctrl-Right"},
    {K_SL, "Shift-Left"},
    {K_SR, "Shift-Right"},
    {K_SU, "Shift-Up"},
    {K_SD, "Shift-Down"},
    {127, "Backspace"},
    {13, "Enter"},
    {9, "Tab"},
    {0, "Ctrl-Space"},
    {K_ESC, "Esc"},
    {K_PARAPREV, "Ctrl-Up"},
    {K_PARANEXT, "Ctrl-Down"}
};

/* Compare key and preference names without regard to case. */
static int equal(const char *a, const char *b)
{
    while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
        a++;
        b++;
    }
    return !*a && !*b;
}

/* Trim leading and trailing whitespace in place. */
static char *trim(char *s)
{
    char *z;
    while (isspace((unsigned char)*s))
        s++;
    z = s + strlen(s);
    while (z > s && isspace((unsigned char) z[-1]))
        *--z = 0;
    return s;
}

/* Translate a printable key name into an internal key code. */
static int parse_key(const char *s)
{
    size_t i;
    int function_number;
    char c, tail;
    for (i = 0; i < sizeof names / sizeof *names; i++)
        if (equal(s, names[i].name))
            return names[i].key;
    if ((s[0] == 'F' || s[0] == 'f') && sscanf(s + 1, "%d%c", &function_number, &tail) == 1 &&
        function_number >= 1
        && function_number <= 12)
        return K_F1 + function_number - 1;
    if (strlen(s) == 6 && tolower((unsigned char) s[0]) == 'c' && tolower((unsigned char) s[1]) == 't' &&
        tolower((unsigned char) s[2]) == 'r'
        && tolower((unsigned char) s[3]) == 'l' && s[4] == '-') {
        c = toupper((unsigned char) s[5]);
        if ((c >= 'A' && c <= 'Z') || c == '@')
            return CTRL(c);
    }
    if (strlen(s) == 5 && tolower((unsigned char) s[0]) == 'a' && tolower((unsigned char) s[1]) == 'l' &&
        tolower((unsigned char) s[2]) == 't'
        && s[3] == '-' && s[4] >= 33 && s[4] <= 126 && s[4] != '[' && s[4] != ',')
        return ALT(tolower((unsigned char) s[4]));
    return -1;
}

/* Format an internal key code for display. */
void ui_keyname(int k, char *output, size_t capacity)
{
    size_t i;
    for (i = 0; i < sizeof names / sizeof *names; i++)
        if (k == names[i].key) {
            snprintf(output, capacity, "%s", names[i].name);
            return;
        }
    if (k >= K_F1 && k <= K_F12)
        snprintf(output, capacity, "F%d", k - K_F1 + 1);
    else if (k >= ALT(33) && k <= ALT(126))
        snprintf(output, capacity, "Alt-%c", toupper(k - ALT(0)));
    else if (k > 0 && k < 27)
        snprintf(output, capacity, "Ctrl-%c", 'A' + k - 1);
    else
        snprintf(output, capacity, "?");
}

/* Find the command bound to a key code. */
int ui_action(const UiConfig *config, int key)
{
    int action, alias;
    for (action = 1; action < A_COUNT; action++)
        for (alias = 0; alias < 12 && config->key[action][alias] >= 0; alias++)
            if (config->key[action][alias] == key)
                return action;
    return A_NONE;
}

/* Replace an action's key aliases and resolve binding collisions. */
static int bind(UiConfig *config, int action, const char *spec)
{
    int list[12], count = 0, j, i, k;
    char tmp[512], *p, *q;
    if (strlen(spec) >= sizeof tmp)
        return 0;
    strcpy(tmp, spec);
    p = trim(tmp);
    if (*p && !equal(p, "none"))
        while (p) {
            q = strchr(p, ',');
            if (q)
                *q++ = 0;
            k = parse_key(trim(p));
            if (k < 0 || k == K_ESC || count == 11)
                return 0;
            for (j = 0; j < count && list[j] != k; j++);
            if (j == count)
                list[count++] = k;
            p = q;
        }
    for (j = 0; j < count; j++)
        for (i = 1; i < A_COUNT; i++)
            if (i != action) {
                int h = 0;
                while (h < 12 && config->key[i][h] >= 0) {
                    if (config->key[i][h] == list[j]) {
                        memmove(&config->key[i][h], &config->key[i][h + 1], (11 - h)*sizeof (int));
                        config->key[i][11] = -1;
                    } else
                        h++;
                }
            }
    for (j = 0; j < 12; j++)
        config->key[action][j] = j < count ? list[j] : -1;
    return 1;
}

/* The eight standard PostScript families with matching advance metrics.
 * A map target is a family, so bold/italic are still independently resolved. */
const char *const ui_font_names[8] = {
    "Courier",
    "Helvetica",
    "Times",
    "Palatino",
    "Bookman",
    "AvantGarde",
    "NewCenturySchlbk",
    "Helvetica-Narrow"
};

int ui_font_family(const char *name)
{
    int i;
    for (i = 0; i < 8; i++)
        if (equal(name, ui_font_names[i]))
            return i * 4;
    if (equal(name, "Times-Roman"))
        return 8;
    return -1;
}

/* Initialise the default key bindings and preferences. */
void ui_defaults(UiConfig *config)
{
    int a, j;
    memset(config, 0, sizeof *config);
    officeclip_config("auto");
    strcpy(config->print_command, "lpr %s");
    strcpy(config->preview_command, "gv %s");
    strcpy(config->spell_dictionary, "auto");
    config->autosave = 60;
    config->expand_objects = 1;
    for (a = 0; a < A_COUNT; a++)
        for (j = 0; j < 12; j++)
            config->key[a][j] = -1;
    for (a = 1; a < A_COUNT; a++)
        bind(config, a, commands[a].defaults);
}

/* Historical environment override still wins over the RC file. */
static void autosave_override(UiConfig *config)
{
    const char *v = getenv("ODDTEXT_AUTOSAVE_SECONDS");
    char *end;
    long seconds;
    if (!v || !*v)
        return;
    seconds = strtol(v, &end, 10);
    if (!*end && seconds >= 0 && seconds <= 86400)
        config->autosave = (int) seconds;
}

/* Load the user's preferences, keeping defaults for invalid settings. */
void ui_load(UiConfig *config)
{
    const char *path = getenv("ODDTEXT_CONFIG"), *home = getenv("HOME");
    FILE *stream;
    char line[1024];
    int line_number = 0, pass;
    char shared[4096];
    ui_defaults(config);
    if (path && *path)
        snprintf(config->path, sizeof config->path, "%s", path);
    else if (home)
        snprintf(config->path, sizeof config->path, "%s/.oddtextrc", home);
    else
        strcpy(config->path, ".oddtextrc");
    suite_config_path(shared, sizeof shared);
    for (pass = 0; pass < 2; pass++) {
    line_number = 0;
    stream = fopen(pass ? config->path : shared, "r");
    if (!stream) {
        if (pass && errno != ENOENT)
            snprintf(config->warning, sizeof config->warning, "Cannot read preferences: %s", strerror(errno));
        continue;
    }
    while (fgets(line, sizeof line, stream)) {
        char *s = trim(line), *v;
        int a, ok = 0;
        line_number++;
        if (!*s || *s == '#')
            continue;
        v = strchr(s, '=');
        if (v) {
            *v++ = 0;
            s = trim(s);
            v = trim(v);
            if (!strcmp(s, "theme")) {
                a = appearance_theme(v);
                if (a >= 0)
                    config->theme = a, ok = 1;
            } else if (!strncmp(s, "palette.", 8)) {
                ok = appearance_palette_config(s, v);
            } else if (!strcmp(s, "clipboard")) {
                ok = officeclip_config(v);
            } else if (!strcmp(s, "expand_objects")) {
                if (equal(v, "on"))
                    config->expand_objects = 1, ok = 1;
                else if (equal(v, "off"))
                    config->expand_objects = 0, ok = 1;
            } else if (!strcmp(s, "autosave")) {
                char *end;
                long seconds = strtol(v, &end, 10);
                if (*v && !*end && seconds >= 0 && seconds <= 86400)
                    config->autosave = (int) seconds, ok = 1;
            } else if (!strcmp(s, "borders")) {
                for (a = 0; a < BORDER_COUNT; a++)
                    if (equal(v, border_names[a])) {
                        config->borders = a;
                        ok = 1;
                        break;
                    }
            } else if (!strcmp(s, "mouse")) {
                if (equal(v, "auto"))
                    config->mouse = 0, ok = 1;
                else if (equal(v, "on"))
                    config->mouse = 1, ok = 1;
                else if (equal(v, "off"))
                    config->mouse = 2, ok = 1;
            } else if (!strcmp(s, "print_command") && strlen(v) < sizeof config->print_command) {
                strcpy(config->print_command, v);
                ok = 1;
            } else if (!strcmp(s, "preview_command") && strlen(v) < sizeof config->preview_command) {
                strcpy(config->preview_command, v);
                ok = 1;
            } else if (!strcmp(s, "spell_dictionary") && *v && strlen(v) < sizeof config->spell_dictionary) {
                strcpy(config->spell_dictionary, v);
                ok = 1;
            } else if (!strncmp(s, "font_map.", 9) && s[9] &&
                strlen(s + 9) < sizeof config->font_map_source[0]) {
                int target = ui_font_family(v);
                if (target >= 0) {
                    for (a = 0; a < config->font_map_count; a++)
                        if (equal(s + 9, config->font_map_source[a]))
                            break;
                    if (a < FONT_MAP_MAX) {
                        if (a == config->font_map_count)
                            config->font_map_count++;
                        strcpy(config->font_map_source[a], s + 9);
                        config->font_map_target[a] = target;
                        ok = 1;
                    }
                }
            } else if (!strncmp(s, "bind.", 5)) {
                for (a = 1; a < A_COUNT; a++)
                    if (!strcmp(s + 5, commands[a].id) ||
                        (a == A_SHARED_TEXT && !strcmp(s+5, "paste-shared-text")) ||
                        (a == A_SHARED_CLEAR && !strcmp(s+5, "clear-shared"))) {
                        ok = bind(config, a, v);
                        break;
                    }
            }
        }
        if (pass && !ok && !*config->warning)
            snprintf(config->warning, sizeof config->warning, "Preferences line %d ignored (invalid setting)",
                line_number);
    }
    fclose(stream);
    }
    autosave_override(config);
}

/* Format the configured key aliases for a command. */
void ui_keys(const UiConfig *config, int action, char *output, size_t capacity, int primary)
{
    int j;
    size_t used = 0;
    output[0] = 0;
    for (j = 0; j < 12 && config->key[action][j] >= 0; j++) {
        char k[32];
        int z;
        ui_keyname(config->key[action][j], k, sizeof k);
        z = snprintf(output + used, capacity - used, "%s%s", j ? ", " : "", k);
        if (z < 0 || (size_t) z >= capacity - used)
            break;
        used += (size_t) z;
        if (primary)
            break;
    }
}

/* Print a complete editable preferences file. */
void ui_print(const UiConfig *config)
{
    int a;
    char s[512];
    puts("# Oddtext preferences: ~/.oddtextrc or ODDTEXT_CONFIG\n# Each bind replaces all aliases; last assignment wins on collision.\n# Use none to unbind. Esc is reserved; contextual dialog keys are fixed.");
    printf("theme = %s\nmouse = %s\nborders = %s\n", themes[config->theme].id,
        config->mouse == 0 ? "auto" : config->mouse == 1 ? "on" : "off",
        border_names[config->borders]);
    printf("clipboard = %s\n", officeclip_mode());
    appearance_palette_print();
    printf("autosave = %d\nprint_command = %s\npreview_command = %s\n", config->autosave, config->print_command,
        config->preview_command);
    printf("spell_dictionary = %s\n", config->spell_dictionary);
    printf("expand_objects = %s\n", config->expand_objects ? "on" : "off");
    puts("# Example: font_map.Calibri = Helvetica");
    for (a = 0; a < config->font_map_count; a++)
        printf("font_map.%s = %s\n", config->font_map_source[a],
            ui_font_names[config->font_map_target[a] / 4]);
    for (a = 1; a < A_COUNT; a++) {
        ui_keys(config, a, s, sizeof s, 0);
        printf("bind.%s = %s\n", commands[a].id, *s ? s : "none");
    }
}
