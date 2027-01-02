/* ODT ZIP packaging, file I/O, text conversion and atomic saves. */
#include "oddtext.h"
#include "odfzip.h"
#include "numbering.h"
#include "fields.h"
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/wait.h>
#include <limits.h>
#include <dirent.h>
#include <strings.h>
static const char document_template[] =
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
"<office:document-content xmlns:office=\"" NS_OFF "\" xmlns:text=\"" NS_TXT "\" xmlns:style=\"" NS_STY "\" xmlns:fo=\"" NS_FO "\" office:version=\"1.2\">"
"<office:automatic-styles></office:automatic-styles><office:body><office:text><text:p/></office:text></office:body></office:document-content>\n";
static const char styles_template[] =
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
"<office:document-styles xmlns:office=\"" NS_OFF "\" xmlns:style=\"" NS_STY "\" xmlns:fo=\"" NS_FO "\" office:version=\"1.2\">"
"<office:styles><style:default-style style:family=\"paragraph\"><style:paragraph-properties fo:margin-bottom=\"0.14in\"/><style:text-properties fo:font-size=\"12pt\"/></style:default-style><style:style style:name=\"Standard\" style:family=\"paragraph\"/><style:style style:name=\"Heading_20_1\" style:default-outline-level=\"1\" style:display-name=\"Heading 1\" style:family=\"paragraph\"><style:paragraph-properties fo:margin-top=\"0.20in\"/><style:text-properties fo:font-size=\"18pt\" fo:font-weight=\"bold\"/></style:style><style:style style:name=\"Heading_20_2\" style:default-outline-level=\"2\" style:display-name=\"Heading 2\" style:family=\"paragraph\"><style:text-properties fo:font-size=\"14pt\" fo:font-weight=\"bold\"/></style:style></office:styles>"
"<office:automatic-styles><style:page-layout style:name=\"Page\"><style:page-layout-properties fo:page-width=\"8.5in\" fo:page-height=\"11in\" fo:margin=\"1in\"/></style:page-layout></office:automatic-styles>"
"<office:master-styles><style:master-page style:name=\"Standard\" style:page-layout-name=\"Page\"/></office:master-styles></office:document-styles>\n";
static const char meta_template[] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><office:document-meta xmlns:office=\"" NS_OFF "\" office:version=\"1.2\"><office:meta/></office:document-meta>";
static const char settings_template[] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><office:document-settings xmlns:office=\"" NS_OFF "\" office:version=\"1.2\"><office:settings/></office:document-settings>";
static const char manifest_template[] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><manifest:manifest xmlns:manifest=\"" NS_MAN "\" manifest:version=\"1.2\"><manifest:file-entry manifest:full-path=\"/\" manifest:version=\"1.2\" manifest:media-type=\"" MIME "\"/><manifest:file-entry manifest:full-path=\"content.xml\" manifest:media-type=\"text/xml\"/><manifest:file-entry manifest:full-path=\"styles.xml\" manifest:media-type=\"text/xml\"/><manifest:file-entry manifest:full-path=\"meta.xml\" manifest:media-type=\"text/xml\"/><manifest:file-entry manifest:full-path=\"settings.xml\" manifest:media-type=\"text/xml\"/></manifest:manifest>";

/* Read the active value of an ODF package member. */
int package_member(Doc *doc, const char *name, Buf *out)
{
    if (!strcmp(name, "content.xml")) {
        doc_xml(doc, out);
        return 1;
    }
    if (!strcmp(name, "styles.xml")) {
        size_t len;
        const char *xml = style_xml(doc, &len);
        add(out, xml, len);
        return 1;
    }
    if (!strcmp(name, "meta.xml") && doc->nm) {
        StyleVersion *version = &doc->metadata[doc->meta_version];
        add(out, version->xml, version->len);
        return 1;
    }
    if (doc->existing)
        return odf_extract(doc->file, name, out);
    if (!strcmp(name, "meta.xml"))
        str(out, meta_template);
    else if (!strcmp(name, "settings.xml"))
        str(out, settings_template);
    else if (!strcmp(name, "META-INF/manifest.xml"))
        str(out, manifest_template);
    else
        return 0;
    return 1;
}

/* Retain immutable metadata revisions independently of content and styles.
 * The original must remain available for undo even after saving a revision. */
int doc_meta_revision(Doc *doc, Buf *xml)
{
    Buf original = {0};
    size_t extra = 0;
    if (doc->tracked || !doc_validate_xml(xml->s, xml->n))
        return 0;
    if (!doc->nm) {
        if (!package_member(doc, "meta.xml", &original))
            return 0;
        extra = original.n;
    }
    if (xml->n > MAX_XML || doc->meta_bytes + extra + xml->n > 4u * 1024u * 1024u) {
        free(original.s);
        err("Metadata revision memory limit reached");
        return 0;
    }
    if (doc->nm + 2 > doc->cm) {
        doc->cm = doc->cm ? doc->cm * 2 : 8;
        doc->metadata = xrealloc(doc->metadata, doc->cm * sizeof *doc->metadata);
    }
    if (!doc->nm) {
        doc->metadata[0] = (StyleVersion){0, original.s, original.n};
        doc->nm = 1;
        doc->meta_bytes = original.n;
    }
    doc->metadata[doc->nm] = (StyleVersion){doc->meta_version, xml->s, xml->n};
    doc->meta_version = doc->nm++;
    doc->meta_bytes += xml->n;
    memset(xml, 0, sizeof *xml);
    return 1;
}

/* List members of an existing or newly created ODF package. */
int package_list(Doc *doc, Buf *out)
{
    char *args[] = {"unzip", "-Z1", doc->file, NULL};
    if (doc->existing)
        return odf_child(NULL, args, out);
    str(out, "mimetype\ncontent.xml\nstyles.xml\nmeta.xml\nsettings.xml\nMETA-INF/manifest.xml\n");
    return 1;
}

static int package_ok(const char *file)
{
    return odf_package_ok(file, MIME, "ODT");
}

/* ODFPY applications sometimes insert plain multiline strings directly into
 * paragraphs. Detect the generator using the expanded XML name; metadata is
 * optional, so failure to read it must not prevent opening the document. */
static int odfpy_generator(const char *file)
{
    Buf meta = {0};
    XmlTree tree;
    size_t i, j;
    int found = 0;
    char saved_error[sizeof error_msg];
    memcpy(saved_error, error_msg, sizeof saved_error);
    memset(&tree, 0, sizeof tree);
    if (odf_extract(file, "meta.xml", &meta) && tree_parse(&tree, 3, "meta.xml", meta.s, meta.n)) {
        for (i = 0; i < tree.count && !found; i++) {
            if (!tree_is(&tree, i, "urn:oasis:names:tc:opendocument:xmlns:meta:1.0|generator"))
                continue;
            if (!tree_is(&tree, tree.n[i].parent, NS_OFF "|meta"))
                continue;
            for (j = tree.n[i].first; j != NO_NODE; j = tree.n[j].next) {
                if (tree.n[j].kind == XN_TEXT && !strncmp(tree.n[j].value, "ODFPY/", 6)) {
                    found = 1;
                    break;
                }
            }
        }
    }
    tree_free(&tree);
    free(meta.s);
    memcpy(error_msg, saved_error, sizeof saved_error);
    return found;
}

/* The active filename format is independent of the editable ODF model.
 * An explicit .txt or .odt suffix selects the output; other names retain
 * the current format. Existing input is identified by ZIP magic first. */
static int suffix(const char *file, const char *ext)
{
    size_t n = strlen(file), m = strlen(ext);
    return n >= m && !strcasecmp(file + n - m, ext);
}

/* Choose the save format from the requested filename and document state. */
int doc_text_target(Doc *doc, const char *file)
{
    if (suffix(file, ".odt"))
        return 0;
    if (suffix(file, ".txt"))
        return 1;
    return doc->plain;
}

/* Import each physical line as one ordinary paragraph. Explicit ODF space
 * and tab elements preserve indentation, trailing whitespace and empty
 * lines. A final empty paragraph records a final newline, if present. */
static int text_import(Doc *doc, const char *file, Buf *xml)
{
    FILE *stream = fopen(file, "rb");
    Buf raw = {0}, body = {0};
    char buf[8192];
    size_t n, i = 0, j, at;
    int eol = 0, ok = 0;
    uint32_t c;
    const char *slot = strstr(document_template, "<text:p/>");
    if (!stream) {
        err("Cannot read text: %s", strerror(errno));
        return 0;
    }
    while ((n = fread(buf, 1, sizeof buf, stream)) != 0) {
        if (raw.n + n > MAX_XML) {
            err("Text file exceeds size limit");
            goto done;
        }
        add(&raw, buf, n);
    }
    if (ferror(stream)) {
        err("Cannot read text: %s", strerror(errno));
        goto done;
    }
    if (raw.n >= 3 && !memcmp(raw.s, "\xef\xbb\xbf", 3)) {
        doc->text_bom = 1;
        i = 3;
    }
    str(&body, "<text:p>");
    while (i < raw.n) {
        at = i;
        c = utfget(raw.s, raw.n, &i);
        if ((c == 0xfffd && (i - at != 3 || memcmp(raw.s + at, "\xef\xbf\xbd", 3))) ||
            (c < 32 && c != '\t' && c != '\r' && c != '\n') || (c >= 127 && c <= 159) || c == 0xfffe ||
            c == 0xffff) {
            err("Not supported UTF-8 text (binary, invalid encoding or control character)");
            goto done;
        }
        if (c == '\r' || c == '\n') {
            int kind = c == '\n' ? 1 : 3;
            if (c == '\r' && i < raw.n && raw.s[i] == '\n') {
                kind = 2;
                i++;
            }
            if (eol && kind != eol) {
                err("Mixed text line endings; normalize before opening");
                goto done;
            }
            eol = kind;
            str(&body, "</text:p><text:p>");
        } else if (c == ' ') {
            j = i;
            while (i < raw.n && raw.s[i] == ' ' && i - j < 99999)
                i++;
            fmt(&body, "<text:s text:c=\"%lu\"/>", (unsigned long)(i - j + 1));
        } else if (c == '\t')
            str(&body, "<text:tab/>");
        else if (c == '&')
            str(&body, "&amp;");
        else if (c == '<')
            str(&body, "&lt;");
        else if (c == '>')
            str(&body, "&gt;");
        else
            utfput(&body, c);
        if (body.n > MAX_XML - 1024) {
            err("Expanded text exceeds XML size limit");
            goto done;
        }
    }
    str(&body, "</text:p>");
    doc->text_eol = eol ? eol : 1;
    add(xml, document_template, (size_t)(slot - document_template));
    add(xml, body.s, body.n);
    str(xml, slot + strlen("<text:p/>"));
    ok = 1;
done:
    fclose(stream);
    free(raw.s);
    free(body.s);
    return ok;
}

/* Load an ODT or plain text document, or initialise a new document. */
int doc_load(Doc *doc, const char *file)
{
    Buf xml = {0}, styles = {0};
    struct stat st;
    memset(doc, 0, sizeof *doc);
    doc->text_eol = 1;
    if (file && *file) {
        doc->file = odf_absolute(file);
        if (!doc->file)
            return 0;
        if (stat(doc->file, &st) == 0) {
            FILE *stream;
            unsigned char magic[4];
            size_t n;
            if (!S_ISREG(st.st_mode)) {
                err("Not a regular file");
                return 0;
            }
            stream = fopen(doc->file, "rb");
            if (!stream) {
                err("Cannot open %s: %s", file, strerror(errno));
                return 0;
            }
            n = fread(magic, 1, sizeof magic, stream);
            if (ferror(stream)) {
                fclose(stream);
                err("Cannot read input file");
                return 0;
            }
            fclose(stream);
            if (suffix(file, ".odt") || (n == 4 && magic[0] == 'P' && magic[1] == 'K' &&
                    ((magic[2] == 3 && magic[3] == 4) || (magic[2] == 5 && magic[3] == 6) || (magic[2] == 7 &&
                        magic[3] == 8)))) {
                if (!package_ok(doc->file) || !odf_extract(doc->file, "content.xml", &xml) || !odf_extract(doc->file,
                        "styles.xml",
                        &styles)) {
                    free(xml.s);
                    free(styles.s);
                    return 0;
                }
                doc->existing = 1;
                doc->odfpy_newlines = odfpy_generator(doc->file);
            } else {
                if (!text_import(doc, doc->file, &xml)) {
                    free(xml.s);
                    return 0;
                }
                doc->plain = doc->text_existing = 1;
            }
            doc->st = st;
        } else if (errno != ENOENT) {
            err("Cannot open %s: %s", file, strerror(errno));
            return 0;
        } else {
            struct stat l;
            if (lstat(doc->file, &l) == 0) {
                err("Refusing dangling symlink");
                return 0;
            }
            doc->plain = suffix(file, ".txt");
        }
    }
    if (!doc->existing) {
        if (!xml.s)
            str(&xml, document_template);
        str(&styles, styles_template);
    }
    {
        int ok = doc_parse(doc, xml.s, xml.n, styles.s, styles.n);
        free(styles.s);
        if (ok && doc->plain && doc->tree->limited) {
            err("Text exceeds document structure limit");
            return 0;
        }
        return ok;
    }
}

/* Write a complete byte buffer to a file descriptor. */
/* Check whether the original file has been modified externally. */
static int unchanged(Doc *doc)
{
    struct stat st;
    if (stat(doc->file, &st) < 0 || st.st_dev != doc->st.st_dev || st.st_ino != doc->st.st_ino ||
        st.st_size != doc->st.st_size
        || st.st_mtime != doc->st.st_mtime || st.st_ctime != doc->st.st_ctime
#if defined(__linux__) && defined(__GLIBC__) && (__GLIBC__>2 || (__GLIBC__==2 && __GLIBC_MINOR__>=12))
        || st.st_mtim.tv_nsec != doc->st.st_mtim.tv_nsec || st.st_ctim.tv_nsec != doc->st.st_ctim.tv_nsec
#endif
       ) {
        err("Original changed on disk; reopen before editing further");
        return 0;
    }
    return 1;
}

/* Parse the original manifest without changing its lexical representation.
 * Refuse malformed manifests rather than silently dropping foreign entries. */
static int picture_manifest(Doc *doc, Buf *raw, XmlTree *tree, size_t *root)
{
    size_t i;
    *root = NO_NODE;
    if (!package_member(doc, "META-INF/manifest.xml", raw) ||
        !tree_parse(tree, 0, "manifest", raw->s, raw->n) || tree->limited)
        goto bad;
    for (i = 0; i < tree->count; i++)
        if (tree_is(tree, i, NS_MAN "|manifest") && tree->n[i].parent != NO_NODE &&
            tree->n[tree->n[i].parent].kind == XN_PART) {
            *root = i;
            return 1;
        }
bad:
    err("Cannot safely update the package manifest");
    return 0;
}

static int picture_read(PictureResource *r, Buf *out)
{
    char b[8192];
    size_t n, left = r->len;
    if (fseek(r->stream, 0, SEEK_SET))
        return 0;
    while (left) {
        n = fread(b, 1, left < sizeof b ? left : sizeof b, r->stream);
        if (!n)
            return 0;
        add(out, b, n);
        left -= n;
    }
    return 1;
}

static void picture_dispose(Doc *doc, size_t i)
{
    PictureResource *r = &doc->pictures[i];
    doc->picture_bytes -= r->len;
    fclose(r->stream);
    free(r->name);
}

void package_drop_picture(Doc *doc)
{
    if (doc->npictures)
        picture_dispose(doc, --doc->npictures);
}

void package_free_pictures(Doc *doc)
{
    while (doc->npictures)
        package_drop_picture(doc);
    free(doc->pictures);
    doc->pictures = NULL;
}

static int member_collision(Doc *doc, const Buf *list, XmlTree *manifest,
    const char *name)
{
    const char *p, *end;
    size_t i, len = strlen(name);
    for (p = list->s; p && *p; p = end ? end + 1 : NULL) {
        size_t n;
        end = strchr(p, '\n');
        n = end ? (size_t)(end - p) : strlen(p);
        if (n >= len && !memcmp(p, name, len) && (n == len || p[len] == '/'))
            return 1;
    }
    for (i = 0; i < manifest->count; i++) {
        const char *path = xml_attr(&manifest->n[i], NS_MAN "|full-path");
        if (path && !strncmp(path, name, len) && (!path[len] || path[len] == '/'))
            return 1;
    }
    for (i = 0; i < doc->npictures; i++)
        if (!strcmp(doc->pictures[i].name, name))
            return 1;
    /* Avoid satisfying dangling references in current or undo revisions.
     * Generated safe paths are literal in our lexical source revisions. */
    for (i = 0; i < doc->nsource; i++)
        if (strstr(doc->sources[i].xml, name))
            return 1;
    /* Also handle character references in the currently parsed tree. */
    for (i = 0; doc->tree && i < doc->tree->count; i++) {
        const char *href = xml_attr(&doc->tree->n[i], NS_XLINK "|href");
        if (href && !strcmp(href, name))
            return 1;
    }
    return 0;
}

/* Spool each immutable compressed resource once, outside the XML history.
 * tmpfile() is removed by libc on close and by the OS after a crash.
 * Bound the pending spool independently of the native XML limits. */
const char *package_stage_picture(Doc *doc, const char *filename, const Buf *data, int png)
{
    Buf manifest = {0}, list = {0};
    XmlTree tree = {0};
    size_t root, i, n;
    const char *base = strrchr(filename, '/'), *ext, *result = NULL;
    char stem[65], name[128];
    unsigned suffix = 1;
    FILE *stream;
    PictureResource *r;
    if (!data->n || data->n > 8u*1024u*1024u ||
        doc->picture_bytes + data->n > 64u*1024u*1024u || doc->npictures >= 256) {
        err("Pending picture spool limit reached; save and reopen");
        return NULL;
    }
    if ((doc->existing && !unchanged(doc)) || !package_list(doc, &list) ||
        !picture_manifest(doc, &manifest, &tree, &root))
        goto done;
    base = base ? base + 1 : filename;
    ext = strrchr(base, '.');
    n = ext && ext > base ? (size_t)(ext - base) : strlen(base);
    if (n > sizeof stem - 1)
        n = sizeof stem - 1;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)base[i];
        stem[i] = ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_') ? (char)c : '_';
    }
    stem[n] = 0;
    if (!n)
        strcpy(stem, "image");
    do {
        if (suffix == 1)
            snprintf(name, sizeof name, "Pictures/%s.%s", stem, png ? "png" : "jpg");
        else
            snprintf(name, sizeof name, "Pictures/%s-%u.%s", stem, suffix, png ? "png" : "jpg");
        suffix++;
    } while (member_collision(doc, &list, &tree, name) && suffix < 100000);
    if (suffix >= 100000) {
        err("Cannot allocate a unique picture member name");
        goto done;
    }
    stream = tmpfile();
    if (!stream || fwrite(data->s, 1, data->n, stream) != data->n || fflush(stream)) {
        if (stream)
            fclose(stream);
        err("Cannot spool picture data: %s", strerror(errno));
        goto done;
    }
    doc->pictures = xrealloc(doc->pictures, (doc->npictures + 1)*sizeof *doc->pictures);
    r = &doc->pictures[doc->npictures++];
    r->name = xs(name);
    r->stream = stream;
    r->len = data->n;
    r->png = png;
    r->active = 0;
    doc->picture_bytes += data->n;
    result = r->name;
done:
    tree_free(&tree);
    free(manifest.s);
    free(list.s);
    return result;
}

/* The save snapshot selects resources from the assembled XML, not from
 * the undo stack. Unreferenced pending bytes stay in the spool for redo. */
static int picture_select(Doc *doc, const Buf *xml)
{
    XmlTree tree = {0};
    size_t i, j;
    if (!doc->npictures)
        return 1;
    for (j = 0; j < doc->npictures; j++)
        doc->pictures[j].active = 0;
    if (!tree_parse(&tree, 0, "picture-references", xml->s, xml->n) || tree.limited) {
        tree_free(&tree);
        err("Cannot validate pending picture references");
        return 0;
    }
    for (i = 0; i < tree.count; i++) {
        const char *href = xml_attr(&tree.n[i], NS_XLINK "|href");
        if (href)
            for (j = 0; j < doc->npictures; j++)
                if (!strcmp(href, doc->pictures[j].name))
                    doc->pictures[j].active = 1;
    }
    tree_free(&tree);
    return 1;
}

/* Copy the spool to a private staging member without buffering a second
 * compressed image in RAM. Compare the ZIP extraction in bounded chunks. */
static int picture_stage_file(PictureResource *r, const char *path)
{
    char buf[8192];
    size_t left = r->len, n;
    int fd, ok = 1;
    if (fseek(r->stream, 0, SEEK_SET))
        return 0;
    fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0)
        return 0;
    while (left) {
        n = fread(buf, 1, left < sizeof buf ? left : sizeof buf, r->stream);
        if (!n || !odf_writeall(fd, buf, n)) {
            ok = 0;
            break;
        }
        left -= n;
    }
    if (close(fd) < 0)
        ok = 0;
    return ok;
}

static int picture_verify(PictureResource *r, const Buf *data)
{
    char buf[8192];
    size_t pos = 0, n;
    if (data->n != r->len || fseek(r->stream, 0, SEEK_SET))
        return 0;
    while (pos < data->n) {
        n = fread(buf, 1, data->n - pos < sizeof buf ? data->n - pos : sizeof buf,
            r->stream);
        if (!n || memcmp(buf, data->s + pos, n))
            return 0;
        pos += n;
    }
    return 1;
}

/* Append manifest entries lexically and add only active new file members.
 * The original archive is never modified until all bytes are verified. */
static int picture_write(Doc *doc, const char *dir, const char *archive, const Buf *xml)
{
    Buf raw = {0}, entries = {0}, manifest = {0}, path = {0};
    XmlTree tree = {0};
    size_t root, i, n = 0;
    int ok = 0, made_pictures = 0;
    char *add_manifest[] = {"zip", "-q", "-X", "archive.odt", "META-INF/manifest.xml", NULL};
    if (!picture_select(doc, xml))
        return 0;
    for (i = 0; i < doc->npictures; i++)
        if (doc->pictures[i].active) {
            PictureResource *r = &doc->pictures[i];
            fmt(&entries, "<manifest:file-entry xmlns:manifest=\"" NS_MAN
                "\" manifest:full-path=\"%s\" manifest:media-type=\"image/%s\"/>",
                r->name, r->png ? "png" : "jpeg");
            n++;
        }
    if (!n) {
        ok = 1;
        goto done;
    }
    if (!picture_manifest(doc, &raw, &tree, &root))
        goto done;
    if (tree.n[root].close_start < tree.n[root].open_end) {
        /* Expand a self-closing manifest root without changing its prefix. */
        size_t a = tree.n[root].start + 1, z = a;
        Buf tail = {0};
        while (z < raw.n && raw.s[z] != '/' && raw.s[z] != '>' &&
            raw.s[z] != ' ' && raw.s[z] != '\t' && raw.s[z] != '\n' && raw.s[z] != '\r')
            z++;
        str(&tail, ">");
        add(&tail, entries.s, entries.n);
        str(&tail, "</");
        add(&tail, raw.s + a, z - a);
        str(&tail, ">");
        ok = tree_replace(&tree, 0, tree.n[root].close_start, tree.n[root].open_end,
            tail.s, tail.n, &manifest);
        free(tail.s);
        if (!ok)
            goto done;
        ok = 0;
    } else if (!tree_replace(&tree, 0, tree.n[root].close_start, tree.n[root].close_start,
        entries.s, entries.n, &manifest))
        goto done;
    if (!doc_validate_xml(manifest.s, manifest.n))
        goto done;
    fmt(&path, "%s/Pictures", dir);
    if (mkdir(path.s, 0700) < 0)
        goto done;
    made_pictures = 1;
    for (i = 0; i < doc->npictures; i++) {
        PictureResource *r = &doc->pictures[i];
        Buf verify = {0}, member_path = {0};
        char *args[] = {"zip", "-q", "-X", "-0", "archive.odt", r->name, NULL};
        int good;
        if (!r->active)
            continue;
        fmt(&member_path, "%s/%s", dir, r->name);
        good = picture_stage_file(r, member_path.s) && odf_child(dir, args, NULL) &&
            odf_extract(archive, r->name, &verify) && picture_verify(r, &verify);
        unlink(member_path.s);
        free(member_path.s);
        free(verify.s);
        if (!good) {
            err("Picture ZIP verification failed; original untouched");
            goto done;
        }
    }
    {
        Buf mdir = {0}, mfile = {0}, verify = {0};
        int good;
        fmt(&mdir, "%s/META-INF", dir);
        fmt(&mfile, "%s/META-INF/manifest.xml", dir);
        good = mkdir(mdir.s, 0700) == 0 || errno == EEXIST;
        if (good && unlink(mfile.s) < 0 && errno != ENOENT)
            good = 0;
        good = good && odf_putfile(dir, "META-INF/manifest.xml", manifest.s, manifest.n) &&
            odf_child(dir, add_manifest, NULL) &&
            odf_extract(archive, "META-INF/manifest.xml", &verify) &&
            verify.n == manifest.n && !memcmp(verify.s, manifest.s, manifest.n);
        free(mdir.s);
        free(mfile.s);
        free(verify.s);
        if (!good) {
            err("Manifest ZIP verification failed; original untouched");
            goto done;
        }
    }
    ok = 1;
done:
    if (made_pictures)
        rmdir(path.s);
    tree_free(&tree);
    free(raw.s);
    free(entries.s);
    free(manifest.s);
    free(path.s);
    return ok;
}

/* After a normal save, active resources are now in the original archive.
 * Keep only unsaved resources needed by an alternate undo/redo revision. */
static void picture_saved(Doc *doc)
{
    size_t i, next = 0;
    for (i = 0; i < doc->npictures; i++)
        if (doc->pictures[i].active)
            picture_dispose(doc, i);
        else
            doc->pictures[next++] = doc->pictures[i];
    doc->npictures = next;
}

/* Read only literal Pictures/ members from the pending spool or original
 * archive. Info-ZIP accepts wildcard patterns; reject those and traversal.
 * An externally replaced document must not supply unrelated image data. */
int package_picture(Doc *doc, const char *name, Buf *out)
{
    const unsigned char *p = (const unsigned char *) name;
    const char *component;
    size_t n;
    if (strncmp(name, "Pictures/", 9) || strlen(name) > 1024)
        return 0;
    for (; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                (*p >= '0' && *p <= '9') || *p == '.' || *p == '_' ||
                *p == '-' || *p == '/'))
            return 0;
    component = name + 9;
    for (; ;) {
        const char *slash = strchr(component, '/');
        n = slash ? (size_t)(slash - component) : strlen(component);
        if (!n || (n == 1 && *component == '.') ||
            (n == 2 && !memcmp(component, "..", 2)))
            return 0;
        if (!slash)
            break;
        component = slash + 1;
    }
    for (n = 0; n < doc->npictures; n++)
        if (!strcmp(doc->pictures[n].name, name))
            return picture_read(&doc->pictures[n], out);
    return doc->existing && unchanged(doc) && odf_extract(doc->file, name, out);
}

/* Assemble an ODT package and atomically replace the destination. */
static int doc_write(Doc *doc, const char *file, int recovery)
{
    char dir[] = "/tmp/oddtext-XXXXXX";
    char *target = odf_absolute(file);
    Buf xml = {0}, archive = {0}, tmp = {0}, buffer = {0};
    struct stat st, l;
    int same = 0, fd = -1, ok = 0, stage = 0, write_styles = 0, write_meta = 0;
    size_t meta_len = 0;
    const char *meta = meta_template;
    size_t styles_len;
    const char *styles = style_xml(doc, &styles_len);
    char *add_content[] = {"zip", "-q", "-X", "archive.odt", "content.xml", NULL};
    char *add_both[] = {"zip", "-q", "-X", "archive.odt", "content.xml", "styles.xml", NULL};
    char *add_meta[] = {"zip", "-q", "-X", "archive.odt", "meta.xml", NULL};
    char *add_mime[] = {"zip", "-q", "-X", "-0", "archive.odt", "mimetype", NULL};
    char *add_rest[] = {
        "zip",
        "-q",
        "-X",
        "archive.odt",
        "content.xml",
        "styles.xml",
        "meta.xml",
        "settings.xml",
        "META-INF/manifest.xml",
        NULL
    };
    if (!target)
        return 0;
    meta_len = strlen(meta_template);
    if (doc->nm) {
        meta = doc->metadata[doc->meta_version].xml;
        meta_len = doc->metadata[doc->meta_version].len;
    }
    if (lstat(target, &l) == 0) {
        if (S_ISLNK(l.st_mode)) {
            err("Refusing to replace symlink; use real filename");
            goto done;
        }
        if (recovery && S_ISREG(l.st_mode) && l.st_uid == getuid() && l.st_nlink == 1)
            same = 1;
        else if (doc->existing && stat(target, &st) == 0 && st.st_dev == doc->st.st_dev && st.st_ino == doc->st.st_ino &&
            doc->file
            && !strcmp(target, doc->file))
            same = 1;
        else {
            err("Destination already exists; choose another filename");
            goto done;
        }
    } else if (errno != ENOENT) {
        err("Cannot access destination: %s", strerror(errno));
        goto done;
    }
    if ((doc->existing || doc->text_existing) && !unchanged(doc))
        goto done;
    doc_xml(doc, &xml);
    if(!doc->tracked && xml.s && (strstr(xml.s,"sequence-ref") || strstr(xml.s,"bookmark-ref") ||
        strstr(xml.s,"reference-ref") || strstr(xml.s,"separation-character"))) {
        Buf refreshed={0};
        if(fields_refresh(doc,&xml,&refreshed,1)) {
            free(xml.s);xml=refreshed;
        } else free(refreshed.s);
    }
    struct_list_positions(&xml);
    if (xml.n > MAX_XML) {
        err("Document XML exceeds size limit");
        goto done;
    }
    if (!doc_validate_xml(xml.s, xml.n))
        goto done;
    if (!mkdtemp(dir)) {
        err("Cannot create staging directory");
        goto done;
    }
    stage = 1;
    fmt(&archive, "%s/archive.odt", dir);
    if (!odf_putfile(dir, "content.xml", xml.s, xml.n))
        goto done;
    if (doc->existing) {
        fd = open(archive.s, O_CREAT | O_EXCL | O_WRONLY, 0600);
        if (fd < 0 || !odf_copyto(doc->file, fd)) {
            err("Cannot copy original archive");
            goto done;
        }
        if (close(fd) < 0) {
            fd = -1;
            err("Cannot close staged archive");
            goto done;
        }
        fd = -1;
        /* zip -FS is deliberately not used: every other package member must survive. */
        {
            Buf prior = {0};
            int readok = odf_extract(doc->file, "styles.xml", &prior);
            if (!readok) {
                free(prior.s);
                goto done;
            }
            write_styles = prior.n != styles_len || memcmp(prior.s, styles, styles_len);
            free(prior.s);
        }
        if (write_styles && (!doc_validate_xml(styles, styles_len) || !odf_putfile(dir, "styles.xml", styles,
                    styles_len)))
            goto done;
        if (!odf_child(dir, write_styles ? add_both : add_content, NULL))
            goto done;
        if (doc->nm) {
            Buf prior = {0};
            int readok = odf_extract(doc->file, "meta.xml", &prior);
            if (!readok) {
                free(prior.s);
                goto done;
            }
            write_meta = prior.n != meta_len || memcmp(prior.s, meta, meta_len);
            free(prior.s);
            if (write_meta && (!doc_validate_xml(meta, meta_len) || !odf_putfile(dir, "meta.xml", meta, meta_len) ||
                    !odf_child(dir,
                        add_meta, NULL)))
                goto done;
        }
    } else {
        fmt(&buffer, "%s/META-INF", dir);
        if (mkdir(buffer.s, 0700) < 0 || !odf_putfile(dir, "mimetype", MIME, strlen(MIME)) || !odf_putfile(dir,
                "styles.xml",
                styles, styles_len) || !odf_putfile(dir, "meta.xml", meta, meta_len) || !odf_putfile(dir, "settings.xml",
                settings_template,
                strlen(settings_template)) || !odf_putfile(dir, "META-INF/manifest.xml", manifest_template,
                strlen(manifest_template))
            || !odf_child(dir, add_mime, NULL) || !odf_child(dir, add_rest, NULL))
            goto done;
    }
    if (!picture_write(doc, dir, archive.s, &xml))
        goto done;
    /* Check actual output; zip may skip an update when archive timestamps are newer. */
    {
        Buf verify = {0};
        int good = odf_extract(archive.s, "content.xml", &verify) && verify.n == xml.n && !memcmp(verify.s, xml.s,
            xml.n);
        free(verify.s);
        if (!good) {
            err("ZIP update verification failed; original untouched");
            goto done;
        }
    }
    if (write_styles || !doc->existing) {
        Buf v = {0};
        int good = odf_extract(archive.s, "styles.xml", &v) && v.n == styles_len && !memcmp(v.s, styles,
            styles_len);
        free(v.s);
        if (!good) {
            err("Styles ZIP verification failed; original untouched");
            goto done;
        }
    }
    if (write_meta || !doc->existing) {
        Buf v = {0};
        int good = odf_extract(archive.s, "meta.xml", &v) && v.n == meta_len && !memcmp(v.s, meta, meta_len);
        free(v.s);
        if (!good) {
            err("Metadata ZIP verification failed; original untouched");
            goto done;
        }
    }
    fmt(&tmp, "%s.oddtext-XXXXXX", target);
    fd = mkstemp(tmp.s);
    if (fd < 0 || !odf_copyto(archive.s, fd)) {
        err("Cannot write destination: %s", strerror(errno));
        goto done;
    }
    if (same && !recovery && fchmod(fd, l.st_mode & 0777) < 0) {
        err("Cannot preserve file permissions");
        goto done;
    }
    if (fsync(fd) < 0) {
        err("Cannot sync destination");
        goto done;
    }
    if (close(fd) < 0) {
        fd = -1;
        err("Cannot close destination");
        goto done;
    }
    fd = -1;
    if ((doc->existing || doc->text_existing) && !unchanged(doc))
        goto done;
    if (same) {
        if (rename(tmp.s, target) < 0) {
            err("Cannot replace destination: %s", strerror(errno));
            goto done;
        }
    } else {
        if (link(tmp.s, target) < 0) {
            err("Cannot install destination: %s", strerror(errno));
            goto done;
        }
        unlink(tmp.s);
    }
    if (recovery) {
        ok = 1;
        goto done;
    }
    if (stat(target, &doc->st) < 0) {
        err("Saved but could not stat destination");
        goto done;
    }
    free(doc->file);
    doc->file = target;
    target = NULL;
    doc->existing = 1;
    doc->plain = doc->text_existing = 0;
    picture_saved(doc);
    ok = 1;
done:
    if (fd >= 0)
        close(fd);
    if (tmp.s)
        unlink(tmp.s);
    if (stage)
        odf_cleanup(dir);
    free(target);
    free(xml.s);
    free(archive.s);
    free(tmp.s);
    free(buffer.s);
    return ok;
}

/* Save the current document to its ODT destination. */
int doc_save(Doc *doc, const char *file)
{
    return doc_write(doc, file, 0);
}

/* A text-origin document starts with the standard template and only plain
 * paragraphs. Treat any structural/style/metadata revision conservatively
 * as potentially formatted, even if its visible appearance is unchanged.
 * Undo restores the revision indices; unused generated paths do not count. */
int doc_text_loss(Doc *doc)
{
    size_t i, j;
    if (doc->existing || doc->source || doc->version || doc->meta_version || doc->tracked)
        return 1;
    for (i = 0; i < doc->n; i++) {
        Block *block = &doc->b[i];
        if (block->hidden)
            continue;
        if (block->ro || block->invisible || block->heading || *block->style || block->empty_path ||
            block->list != NO_NODE || block->table != NO_NODE || strcmp(block->label, "p"))
            return 1;
        if (doc->np > 1)
            for (j = 0; j < block->n; j++)
                if (block->g[j].path)
                    return 1;
    }
    return 0;
}

/* Write a line ending in the selected text file convention. */
static void text_newline(Buf *out, int eol)
{
    str(out, eol == 2 ? "\r\n" : eol == 3 ? "\r" : "\n");
}

/* Serialize the entire logical document, not the wrapped/folded screen.
 * For formatted documents this is deliberately a readable projection:
 * list labels and unsupported object markers are text, not ODF features. */
void doc_text(Doc *doc, Buf *out, int native_text)
{
    size_t i, j;
    int first = 1, eol = native_text ? doc->text_eol : 1;
    if (!native_text)
        outline_refresh(doc);
    if (native_text && doc->text_bom)
        str(out, "\xef\xbb\xbf");
    for (i = 0; i < doc->n; i++) {
        Block *block = &doc->b[i];
        int k;
        if (block->hidden || block->invisible)
            continue;
        if (!first)
            text_newline(out, eol);
        first = 0;
        if (block->outline_label && !native_text)
            fmt(out,"%s ",block->outline_label);
        if (block->list != NO_NODE) {
            for (k = 1; k < block->list_level; k++)
                str(out, "  ");
            if (block->list_first) {
                if (block->list_ordered)
                    fmt(out, "%d. ", block->list_number);
                else
                    str(out, "\xe2\x80\xa2 ");
            } else
                str(out, "  ");
        }
        if (block->ro && !block->n && strcmp(block->label, "p") && strcmp(block->label, "h"))
            fmt(out, "[%s]", block->label);
        for (j = 0; j < block->n; j++) {
            uint32_t c = block->g[j].ch;
            unsigned atom=path_atom(doc,block->g[j].path);
            if(atom && (doc->paths[atom].atom==ATOM_BOOKMARK || doc->paths[atom].atom==ATOM_FIELD ||
                doc->paths[atom].atom==ATOM_SEQUENCE)) {
                size_t node=doc_atom_node(doc,block,atom);
                if(doc->paths[atom].atom!=ATOM_BOOKMARK && node!=NO_NODE)
                    { Buf v={0}; if(fields_cached(doc->tree,node,&v)) add(out,v.s,v.n); free(v.s); }
                while(j+1<block->n && path_atom(doc,block->g[j+1].path)==atom) j++;
                continue;
            }
            if (c == '\n')
                text_newline(out, eol);
            else
                utfput(out, c);
        }
    }
    if (!native_text && !doc->plain && out->n && out->s[out->n - 1] != '\n')
        text_newline(out, 1);
}

/* Install plain text atomically using the same no-clobber policy as ODT.
 * A lossy export is always a new file and cannot change active identity. */
int doc_save_text(Doc *doc, const char *file, int export_copy)
{
    char *target = odf_absolute(file);
    Buf out = {0}, tmp = {0};
    struct stat l;
    int same = 0, fd = -1, ok = 0;
    if (!target)
        return 0;
    if (!export_copy && doc_text_loss(doc)) {
        err("Formatting would be lost; save as ODT or export a text copy");
        goto done;
    }
    if (lstat(target, &l) == 0) {
        if (!export_copy && doc->text_existing && S_ISREG(l.st_mode) && doc->file &&
            !strcmp(target, doc->file) && l.st_dev == doc->st.st_dev && l.st_ino == doc->st.st_ino)
            same = 1;
        else {
            err("Destination already exists; choose another filename");
            goto done;
        }
    } else if (errno != ENOENT) {
        err("Cannot access destination: %s", strerror(errno));
        goto done;
    }
    if ((doc->existing || doc->text_existing) && !unchanged(doc))
        goto done;
    doc_text(doc, &out, doc->plain || !export_copy);
    fmt(&tmp, "%s.oddtext-XXXXXX", target);
    fd = mkstemp(tmp.s);
    if (fd < 0 || !odf_writeall(fd, out.s, out.n)) {
        err("Cannot write text: %s", strerror(errno));
        goto done;
    }
    if (same && fchmod(fd, l.st_mode & 0777) < 0) {
        err("Cannot preserve file permissions");
        goto done;
    }
    if (fsync(fd) < 0) {
        err("Cannot sync text destination");
        goto done;
    }
    if (close(fd) < 0) {
        fd = -1;
        err("Cannot close text destination");
        goto done;
    }
    fd = -1;
    if ((doc->existing || doc->text_existing) && !unchanged(doc))
        goto done;
    if (same) {
        if (rename(tmp.s, target) < 0) {
            err("Cannot replace destination: %s", strerror(errno));
            goto done;
        }
    } else {
        if (link(tmp.s, target) < 0) {
            err("Cannot install destination: %s", strerror(errno));
            goto done;
        }
        unlink(tmp.s);
    }
    if (!export_copy) {
        if (stat(target, &doc->st) < 0) {
            err("Saved but could not stat destination");
            goto done;
        }
        free(doc->file);
        doc->file = target;
        target = NULL;
        doc->plain = doc->text_existing = 1;
    }
    ok = 1;
done:
    if (fd >= 0)
        close(fd);
    if (tmp.s)
        unlink(tmp.s);
    free(tmp.s);
    free(out.s);
    free(target);
    return ok;
}

/* Only called with a private per-session recovery filename. Original file
 * identity and saved revision must not change when making a snapshot. */
int doc_snapshot(Doc *doc, const char *file)
{
    return doc_write(doc, file, 1);
}

/* Read-only diagnostics deliberately do not call doc_load: malformed,
   signed, missing-style or partly broken packages can still be inspected. */
static int diag_tree(const char *file, XmlTree *tree, Buf *list, int verbose)
{
    const char *parts[] = {"content.xml", "styles.xml", "META-INF/manifest.xml", "meta.xml", "settings.xml"};
    char *path = odf_absolute(file);
    int i, problems = 0;
    char *args[] = {"unzip", "-Z1", path, NULL};
    memset(tree, 0, sizeof *tree);
    if (!path || !odf_child(NULL, args, list)) {
        fprintf(stderr, "Cannot read ZIP member list: %s\n", error_msg);
        free(path);
        return -1;
    }
    for (i = 0; i < 5; i++) {
        Buf buffer = {0};
        if (odf_extract(path, parts[i], &buffer)) {
            int ok = tree_parse(tree, i, parts[i], buffer.s, buffer.n);
            if (verbose)
                printf("%-25s %s\n", parts[i], ok ? "XML well-formed" : "XML ERROR");
            if (!ok)
                problems++;
        } else if (i < 3) {
            if (verbose)
                printf("%-25s MISSING or unreadable\n", parts[i]);
            problems++;
        }
        free(buffer.s);
    }
    free(path);
    return problems;
}

/* Check a package before a diagnostic command proceeds. */
static int check_first(const char *file)
{
    unsigned char h[30], name[8];
    FILE *stream = fopen(file, "rb");
    int ok = 0;
    if (stream) {
        if (fread(h, 1, 30, stream) == 30 && !memcmp(h, "PK\003\004", 4) && h[8] == 0 && h[9] == 0 && h[26] == 8 &&
            h[27] == 0
            && h[28] == 0 && h[29] == 0 && fread(name, 1, 8, stream) == 8 && !memcmp(name, "mimetype", 8))
            ok = 1;
        fclose(stream);
    }
    return ok;
}

/* Run command-line checks on an ODT package. */
int package_check(const char *file)
{
    XmlTree tree;
    Buf list = {0}, mime = {0};
    int n = diag_tree(file, &tree, &list, 1), problem;
    char *path;
    if (n < 0) {
        free(list.s);
        tree_free(&tree);
        return 1;
    }
    path = odf_absolute(file);
    {
        char *args[] = {"unzip", "-tqq", "-P", "", path, NULL};
        if (odf_child(NULL, args, NULL))
            puts("ZIP CRC test              OK");
        else {
            puts("ZIP CRC test              FAILED");
            n++;
        }
    }
    if (check_first(path))
        puts("First stored mimetype     OK");
    else {
        puts("First stored mimetype     WARNING");
        n++;
    }
    if (odf_extract(path, "mimetype", &mime) && mime.n == strlen(MIME) && !memcmp(mime.s, MIME, mime.n))
        puts("ODT MIME type             OK");
    else {
        puts("ODT MIME type             ERROR");
        n++;
    }
    {
        char *p = list.s;
        while (p && *p) {
            char *e = strchr(p, '\n');
            size_t k = e ? (size_t)(e - p) : strlen(p);
            const char *q = e ? e + 1 : NULL;
            if (k && k <= 4096) {
                while (q && *q) {
                    const char *z = strchr(q, '\n');
                    size_t l = z ? (size_t)(z - q) : strlen(q);
                    if (k == l && !strncmp(p, q, k)) {
                        printf("WARNING duplicate ZIP member: %.*s\n", (int) k, p);
                        n++;
                        break;
                    }
                    q = z ? z + 1 : NULL;
                }
            }
            p = e ? e + 1 : NULL;
        }
    }
    problem = tree_diagnose(&tree, list.s, stdout);
    n += problem;
    printf("\n%s (%d finding%s; not a full schema validation).\n",
        n ? "Review required" : "No problems detected",
        n, n == 1 ? "" : "s");
    free(path);
    free(mime.s);
    free(list.s);
    tree_free(&tree);
    return n ? 1 : 0;
}

/* Print the indexed package XML structure. */
int package_tree(const char *file)
{
    XmlTree tree;
    Buf list = {0};
    int n = diag_tree(file, &tree, &list, 0);
    if (n >= 0) {
        tree_print(&tree, stdout);
        puts("ZIP members:");
        if (list.s)
            fputs(list.s, stdout);
    }
    free(list.s);
    tree_free(&tree);
    return n ? 1 : 0;
}

/* Output the requested raw package member. */
int package_raw(const char *file, const char *member)
{
    Buf buffer = {0};
    char *path = odf_absolute(file);
    int ok = 0;
    if (!member || (!strcmp(member, "content.xml") || !strcmp(member, "styles.xml") || !strcmp(member, "meta.xml") ||
            !strcmp(member,
                "settings.xml") || !strcmp(member, "META-INF/manifest.xml"))) {
        if (path && odf_extract(path, member ? member : "content.xml", &buffer)) {
            fwrite(buffer.s, 1, buffer.n, stdout);
            ok = 1;
        }
    } else
        err("Only standard XML member names are supported");
    if (!ok)
        fprintf(stderr, "Oddtext: %s\n", error_msg);
    free(path);
    free(buffer.s);
    return ok ? 0 : 1;
}

/* Recover readable text from a supported XML node. */
static void recover_node(XmlTree *tree, size_t id, int intext)
{
    XmlNode *node = &tree->n[id];
    size_t j;
    int para = node->kind == XN_ELEMENT && (!strcmp(node->name, NS_TXT "|p") || !strcmp(node->name,
            NS_TXT "|h"));
    if (para)
        intext = 1;
    if (intext) {
        if (node->kind == XN_TEXT)
            fputs(node->value, stdout);
        else if (!strcmp(node->name, NS_TXT "|tab"))
            putchar('\t');
        else if (!strcmp(node->name, NS_TXT "|line-break"))
            putchar('\n');
        else if (!strcmp(node->name, NS_TXT "|s")) {
            const char *v = xml_attr(node, NS_TXT "|c");
            long c = v ? strtol(v, NULL, 10) : 1;
            if (c < 1 || c > 100000)
                c = 1;
            while (c--)
                putchar(' ');
        }
    }
    for (j = node->first; j != NO_NODE; j = tree->n[j].next)
        recover_node(tree, j, intext);
    if (para)
        putchar('\n');
}

/* Extract recoverable text from an otherwise unreadable document. */
int package_recover(const char *file)
{
    XmlTree tree;
    Buf buffer = {0};
    char *path = odf_absolute(file);
    int ok;
    size_t i;
    memset(&tree, 0, sizeof tree);
    if (!path || !odf_extract(path, "content.xml", &buffer)) {
        fprintf(stderr, "Cannot extract content.xml: %s\n", error_msg);
        free(path);
        free(buffer.s);
        return 1;
    }
    ok = tree_parse(&tree, 0, "content.xml", buffer.s, buffer.n);
    for (i = 0; i < tree.count; i++)
        if (tree.n[i].kind == XN_ELEMENT && !strcmp(tree.n[i].name, NS_OFF "|text")) {
            recover_node(&tree, i, 0);
            break;
        }
    if (!ok)
        fprintf(stderr, "Partial recovery only: XML parsing stopped at the first error. Source untouched.\n");
    free(path);
    free(buffer.s);
    tree_free(&tree);
    return ok ? 0 : 1;
}
