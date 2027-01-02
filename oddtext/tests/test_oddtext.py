#!/usr/bin/env python3
"""Headless package and PTY regression tests. Requires Python 3 + pexpect."""
import os
import time
import signal
import pathlib
import subprocess
import tempfile
import unittest
import zipfile
import xml.etree.ElementTree as ET

import pexpect

EXE = str(pathlib.Path(__file__).resolve().parents[1] / "oddtext")
TITLE = subprocess.check_output([EXE, "--version"], text=True).strip()
OFF = "urn:oasis:names:tc:opendocument:xmlns:office:1.0"
TXT = "urn:oasis:names:tc:opendocument:xmlns:text:1.0"
STY = "urn:oasis:names:tc:opendocument:xmlns:style:1.0"
FO = "urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0"
TAB = "urn:oasis:names:tc:opendocument:xmlns:table:1.0"
DRAW = "urn:oasis:names:tc:opendocument:xmlns:drawing:1.0"
XLINK = "http://www.w3.org/1999/xlink"
MIME = b"application/vnd.oasis.opendocument.text"
NS = dict(office=OFF, text=TXT, style=STY, fo=FO, table=TAB, draw=DRAW)
TABLE = '<table:table table:name="Example"><table:table-row><table:table-cell><text:p>Keep the table</text:p></table:table-cell></table:table-row></table:table>'
OBJECT = '<text:p>Before <draw:frame><draw:image xlink:href="Pictures/p.png"/></draw:frame> after</text:p>'
LIST = '<text:list><text:list-item><text:p>Keep list</text:p></text:list-item></text:list>'
UNT = '<text:p text:style-name="Body">Untouched &amp; unchanged.</text:p>'
CONTENT = f'''<?xml version="1.0" encoding="UTF-8"?>
<office:document-content xmlns:office="{OFF}" xmlns:text="{TXT}" xmlns:style="{STY}" xmlns:fo="{FO}" xmlns:table="{TAB}" xmlns:draw="{DRAW}" xmlns:xlink="{XLINK}" office:version="1.2"><office:automatic-styles/><office:body><office:text>
<text:p text:style-name="Body">Hello <text:span text:style-name="OldItalic">world</text:span><text:s text:c="2"/>café &amp; tea.</text:p>
{UNT}
{TABLE}
{OBJECT}
{LIST}
<text:p text:style-name="Body"/>
</office:text></office:body></office:document-content>'''
STYLES = f'''<office:document-styles xmlns:office="{OFF}" xmlns:style="{STY}" xmlns:fo="{FO}"><office:styles>
<style:style style:name="Body" style:family="paragraph"><style:paragraph-properties fo:text-align="center"/></style:style>
<style:style style:name="OldItalic" style:family="text"><style:text-properties fo:font-style="italic"/></style:style>
</office:styles></office:document-styles>'''
MAN = "urn:oasis:names:tc:opendocument:xmlns:manifest:1.0"
MANIFEST = (f'<m:manifest xmlns:m="{MAN}" m:version="1.2">'
            '<m:file-entry m:full-path="/" m:media-type="application/vnd.oasis.opendocument.text"/>'
            '<m:file-entry m:full-path="content.xml" m:media-type="text/xml"/>'
            '<m:file-entry m:full-path="styles.xml" m:media-type="text/xml"/>'
            '<m:file-entry m:full-path="Pictures/p.png" m:media-type="image/png"/>'
            '<!-- preserve foreign manifest markup -->'
            '</m:manifest>').encode()
EXTRAS = {"styles.xml": STYLES.encode(), "META-INF/manifest.xml": MANIFEST,
          "Pictures/p.png": b"mock binary payload\0\xff", "meta.xml": b"<meta/>",
          "settings.xml": b"<settings/>", "unknown.bin": bytes(range(256))}

def fixture(path, content=CONTENT, extra=None):
    with zipfile.ZipFile(path, "w") as z:
        z.writestr("mimetype", MIME, compress_type=zipfile.ZIP_STORED)
        z.writestr("content.xml", content.encode(), compress_type=zipfile.ZIP_DEFLATED)
        for name, data in (EXTRAS | (extra or {})).items():
            z.writestr(name, data, compress_type=zipfile.ZIP_DEFLATED)

def open_editor(path, config=None, dimensions=(25,80), home=None):
    ch = pexpect.spawn(EXE, [str(path)], encoding="utf-8", timeout=6,
                       dimensions=dimensions, env={**os.environ, **({"HOME": str(home)} if home else {}), "LC_ALL": "C.UTF-8", "TERM": "xterm", "ODDTEXT_CONFIG": str(config or path.parent / "no-config")})
    ch.expect("(New ODT document|Opened ODT|New text document|Opened text document|Preferences line)")
    return ch

def save(ch):
    # Status messages survive redraws. Consume any pending output before
    # issuing Save, so an earlier "Saved" cannot acknowledge this request.
    while True:
        try:
            ch.expect(r"(?s).+", timeout=0.1)
        except pexpect.TIMEOUT:
            break
    ch.sendcontrol("s")
    ch.expect("Saved ")

def quit_editor(ch):
    ch.send("\x1bq")
    ch.expect(pexpect.EOF)
    ch.close()
    assert ch.exitstatus == 0, ch.exitstatus

def xml(path):
    with zipfile.ZipFile(path) as z:
        return z.read("content.xml")

def dump(path):
    return subprocess.check_output([EXE, "--dump", str(path)], text=True)

class Oddtext(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.p = pathlib.Path(self.temp.name) / "test.odt"

    def tearDown(self):
        self.temp.cleanup()

    def list_fixture(self):
        content = CONTENT.split("<office:text>")[0] + "<office:text>" + (
            '<text:list><text:list-item><text:p>First</text:p></text:list-item>'
            '<text:list-item><text:p>Second</text:p></text:list-item>'
            '<text:list-item><text:p>Third</text:p></text:list-item></text:list>'
            '</office:text></office:body></office:document-content>')
        fixture(self.p, content)
        return content

    def test_exit_dialog_cancel_discard_and_save(self):
        p = self.p.with_suffix('.txt')
        p.write_text('Original')
        ch = open_editor(p)
        ch.send('X'); ch.send('\x1bq'); ch.expect('Save changes')
        ch.expect_exact('[ Cancel ]'); ch.send('\r')
        ch.expect_exact('XOriginal')
        self.assertEqual(p.read_text(), 'Original')
        ch.send('\x1bq'); ch.expect('Save changes')
        ch.send('\t\r'); ch.expect(pexpect.EOF)
        self.assertIn('\x1b[?1049l\x1b[2J\x1b[H', ch.before)
        ch.close(); self.assertEqual(ch.exitstatus, 0)
        self.assertEqual(p.read_text(), 'Original')
        ch = open_editor(p)
        ch.send('Y'); ch.send('\x1bq'); ch.expect('Save changes')
        ch.send('s'); ch.expect(pexpect.EOF); ch.close()
        self.assertEqual(p.read_text(), 'YOriginal')

    def test_slow_odt_operations_show_activity(self):
        import shutil
        fixture(self.p)
        bindir = self.p.parent / 'bin'; bindir.mkdir()
        for tool in ('zip', 'unzip'):
            real = shutil.which(tool)
            if not real: self.skipTest(tool + ' unavailable')
            wrapper = bindir / tool
            wrapper.write_text('#!/bin/sh\nsleep 0.32\nexec "' + real + '" "$@"\n')
            wrapper.chmod(0o755)
        env = {**os.environ, 'PATH': str(bindir) + ':' + os.environ['PATH'],
               'ODDTEXT_CONFIG': str(self.p.parent / 'no-config'),
               'ODDTEXT_AUTOSAVE_SECONDS': '0', 'TERM': 'xterm', 'LC_ALL': 'C.UTF-8'}
        ch = pexpect.spawn(EXE, [str(self.p)], encoding='utf-8', timeout=20,
                           dimensions=(25,80), env=env)
        try:
            ch.expect_exact('Loading document... |')
            ch.expect_exact('Loading document... /')
            ch.expect('Opened ODT')
            ch.send('\x1bt'); ch.expect_exact('Building ODT structure... |')
            ch.expect('D Delete'); ch.send('\x1b'); ch.expect_exact(TITLE)
            ch.send('X'); ch.sendcontrol('s'); ch.expect_exact('Saving document... |')
            ch.expect('Saved '); quit_editor(ch)
        finally:
            ch.close(force=True)
        raw = subprocess.check_output([EXE, '--text', str(self.p)], env=env)
        self.assertNotIn(b'Loading document', raw)

    def test_pl3_numbering_continue_restart_item_and_undo(self):
        prefix=CONTENT.split('<office:text>')[0].replace('<office:automatic-styles/>',
            '<office:automatic-styles><text:list-style style:name="N"><text:list-level-style-number text:level="1" style:num-format="1" text:start-value="3"/></text:list-style></office:automatic-styles>')
        body=('<text:list text:style-name="N"><text:list-item><text:p>First</text:p></text:list-item>'
              '<text:list-item><text:p>Second</text:p></text:list-item></text:list><text:p>Gap</text:p>'
              '<text:list text:style-name="N"><text:list-item><text:p>Third</text:p></text:list-item>'
              '<text:list-item><text:p>Fourth</text:p></text:list-item></text:list>')
        fixture(self.p,prefix+'<office:text>'+body+'</office:text></office:body></office:document-content>')
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send('\x1b[1;5F')
        def numbering(keys):
            ch.send('\x1bml');ch.expect('List numbering');ch.send(keys+'\r');ch.expect('List numbering updated')
        numbering('\x1b[C\x1b[C');save(ch)
        root=ET.fromstring(xml(self.p));lists=root.findall('.//text:list',NS)
        self.assertEqual(lists[1].get(f'{{{TXT}}}continue-list'),lists[0].get('{http://www.w3.org/XML/1998/namespace}id'))
        ps=subprocess.check_output([EXE,'--postscript',str(self.p)])
        for n in (3,4,5,6): self.assertIn(f'({n}.) show'.encode(),ps)
        numbering('\x1b[C\x1b[C\x1b[C');save(ch)
        ps=subprocess.check_output([EXE,'--postscript',str(self.p)])
        self.assertIn(b'(1.) show',ps);self.assertIn(b'(2.) show',ps)
        numbering('\t\x15'+'17');save(ch)
        ps=subprocess.check_output([EXE,'--postscript',str(self.p)])
        self.assertIn(b'(17.) show',ps)
        ch.sendcontrol('z');ch.expect('Undo');save(ch)
        self.assertNotIn(b'start-value="17"',xml(self.p))
        quit_editor(ch)

    def test_pl3_case_and_whole_word_replace(self):
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send('Cat cat CATCH scatter CAT_ CAT.')
        ch.sendcontrol('g');ch.expect('Replace text')
        ch.send('cat\tdog\t\x1b[C\t\x1b[C\t\x1b[C\r')
        ch.expect('Replaced 3; skipped 0')
        save(ch);quit_editor(ch)
        self.assertIn('dog dog CATCH scatter CAT_ dog.',dump(self.p))

    def test_pl3_find_previous_wrap_and_options(self):
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send('Cat CATCH cat')
        ch.send('\x1b[1;5H')
        ch.sendcontrol('f');ch.expect('Find:')
        ch.send('cat\t\x1b[C\t\x1b[C\r');ch.expect('Found')
        ch.send('\x1bev');ch.expect(r'Found \(wrapped\)')
        ch.send('DOG');save(ch);quit_editor(ch)
        self.assertIn('Cat CATCH DOG',dump(self.p))

    def test_pl3_caption_insert_edit_undo(self):
        image=self.p.with_name('figure.png');image.write_bytes(self.raster_png(2,1))
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send('\x1bnm');ch.expect('Insert PNG/JPEG file:');ch.send(str(image)+'\r')
        ch.expect('Image width');ch.sendcontrol('u');ch.send('2in\r');ch.expect('Structure updated')
        save(ch);before=xml(self.p)
        ch.send('\x1bnu');ch.expect('Figure caption');ch.send('Figure 1: A & B\r')
        ch.expect('Caption updated');save(ch)
        after=xml(self.p)
        self.assertIn(b'Figure_20_Caption',after)
        with zipfile.ZipFile(self.p) as f:
            self.assertIn(b'style:name="Figure_20_Caption"',f.read('styles.xml'))
        ps=subprocess.check_output([EXE,'--postscript',str(self.p)])
        self.assertIn(b'(Figure 1: A & B) show',ps)
        ch.send('\x1bnu');ch.expect('Figure caption');ch.sendcontrol('u');ch.send('Updated\r')
        ch.expect('Caption updated');save(ch)
        self.assertIn(b'Updated',xml(self.p))
        ch.sendcontrol('z');ch.expect('Undo');save(ch);self.assertEqual(xml(self.p),after)
        ch.sendcontrol('z');ch.expect('Undo');save(ch);self.assertEqual(xml(self.p),before)
        with zipfile.ZipFile(self.p) as f:
            self.assertNotIn(b'style:name="Figure_20_Caption"',f.read('styles.xml'))
        ch.sendcontrol('y');ch.expect('Redo');save(ch);self.assertEqual(xml(self.p),after)
        quit_editor(ch)

    def test_pl3_width_repeated_columns(self):
        prefix=CONTENT.split('<office:text>')[0]
        body=('<table:table><table:table-column table:number-columns-repeated="3"/>'
              '<table:table-row>'+''.join('<table:table-cell><text:p>'+v+'</text:p></table:table-cell>' for v in ['One','Two','Three'])+
              '</table:table-row></table:table>')
        fixture(self.p,prefix+'<office:text>'+body+'</office:text></office:body></office:document-content>')
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send('\x1bg');ch.expect('Table navigator');ch.send('f');ch.expect('Table formatting')
        ch.send('c');ch.expect('Column width');ch.sendcontrol('u');ch.send('1in\r');ch.expect('Structure updated')
        save(ch);quit_editor(ch)
        root=ET.fromstring(xml(self.p))
        cols=root.findall('.//table:table-column',NS)
        self.assertEqual(len(cols),2)
        self.assertEqual(cols[1].get(f'{{{TAB}}}number-columns-repeated'),'2')
        prop=root.find('.//style:table-column-properties',NS)
        self.assertEqual(prop.get(f'{{{STY}}}column-width'),'1in')
        ps=subprocess.check_output([EXE,'--postscript',str(self.p)])
        # First vertical border after the left page margin at 72+72=144.
        self.assertIn(b'144.000',ps)

    def test_pl3_paged_contents_uses_live_headings(self):
        prefix=CONTENT.split('<office:text>')[0]
        body=('<text:p>Intro</text:p><text:h text:outline-level="1">Alpha</text:h>'+
              ''.join('<text:p>Filler paragraph %d</text:p>'%i for i in range(90))+
              '<text:h text:outline-level="2">Beta</text:h><text:p>Finish</text:p>')
        fixture(self.p,prefix+'<office:text>'+body+'</office:text></office:body></office:document-content>')
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send('\x1bnc');ch.expect('Contents depth');ch.send('\r');ch.expect('Contents inserted: 2 headings')
        save(ch);quit_editor(ch)
        raw=xml(self.p)
        # Change the live heading, but not the cached entry.
        fixture(self.p,raw.decode().replace('>Beta</text:h>','>Changed Beta</text:h>'))
        raw=xml(self.p)
        ps=subprocess.check_output([EXE,'--postscript',str(self.p)])
        import re
        pages=re.split(rb'%%Page: (\d+) \d+\n',ps)
        heading_page=next(int(pages[i-1]) for i in range(2,len(pages),2) if b'(Changed Beta) show' in pages[i] and b'(Finish) show' in pages[i])
        self.assertGreater(heading_page,1)
        self.assertRegex(pages[2],re.compile(rb'\(Changed Beta\) show.*?\([.]+\) show.*?\('+str(heading_page).encode()+rb'\) show',re.S))
        self.assertEqual(xml(self.p),raw)
        import shutil
        if shutil.which('gs'):
            subprocess.run(['gs','-q','-dBATCH','-dNOPAUSE','-sDEVICE=nullpage','-'],
                           input=ps,capture_output=True,check=True)

    def test_format_menu_font_size_strike_and_alignment(self):
        ch=open_editor(self.p)
        ch.send("Marked")
        ch.sendcontrol("a")
        ch.send("\x1bmf");ch.expect("Custom family...")
        ch.send("\x1b[B\r");ch.expect("Property applied locally")
        ch.send("\x1bmz");ch.expect("Custom size...")
        ch.send("c");ch.expect("Enter OK")
        ch.sendcontrol("u");ch.send("18\r");ch.expect("Property applied locally")
        ch.send("\x1bmk");ch.expect("Selection formatted")
        ch.send("\x1bma");ch.expect("Paragraph alignment")
        ch.send("j");ch.expect("Paragraph alignment applied")
        save(ch)
        quit_editor(ch)
        root=ET.fromstring(xml(self.p))
        self.assertIn(b'Liberation Sans',xml(self.p))
        self.assertIn(b'fo:font-size="18pt"',xml(self.p))
        self.assertIn(b'style:text-line-through-style="solid"',xml(self.p))
        self.assertIn(b'fo:text-align="justify"',xml(self.p))
        self.assertEqual(dump(self.p).strip(),"Marked")
        ps=subprocess.check_output([EXE,"--postscript",str(self.p)])
        self.assertIn(b"rlineto",ps)
        self.assertIn(b"(Marked) show",ps)
        html=subprocess.check_output([EXE,"--html",str(self.p)])
        self.assertIn(b"<s>Marked</s>",html)

    def test_script_format_and_symbol_picker(self):
        import re
        ch=open_editor(self.p)
        ch.send("x")
        ch.send("\x1bmr");ch.expect("Superscript on for typing")
        ch.send("2")
        ch.send("\x1bmr");ch.expect("Superscript off for typing")
        ch.send(" + H")
        ch.send("\x1bmt");ch.expect("Subscript on for typing")
        ch.send("2")
        ch.send("\x1bmt");ch.expect("Subscript off for typing")
        ch.send("O = ")
        ch.send("\x1bnr");ch.expect("Special character")
        ch.send("c");ch.expect("Enter OK")
        ch.send("U+03C0\r")
        ch.send("\x1bnr");ch.expect("Special character")
        ch.send("c");ch.expect("Enter OK")
        ch.send("110000\r");ch.expect("Invalid Unicode code point")
        ch.send("\x1bnr");ch.expect("Special character")
        ch.send("\x1b");ch.expect_exact(TITLE)
        save(ch);quit_editor(ch)
        self.assertEqual(dump(self.p).strip(),"x2 + H2O = π")
        self.assertIn(b'style:text-position="super 58%"',xml(self.p))
        self.assertIn(b'style:text-position="sub 58%"',xml(self.p))
        html=subprocess.check_output([EXE,"--html",str(self.p)])
        self.assertIn(b"<sup>2</sup>",html)
        self.assertIn(b"<sub>2</sub>",html)
        r=subprocess.run([EXE,"--postscript",str(self.p)],capture_output=True,check=True)
        self.assertEqual(r.stderr,b"")
        ps=r.stdout
        self.assertIn(b"RW32 12.000 scalefont setfont",ps)
        self.assertIn(b"(p) show",ps)
        scripts=re.findall(rb"[0-9.]+ ([0-9.]+) moveto \(2\) show",ps)
        self.assertEqual(len(scripts),2)
        base=re.search(rb"[0-9.]+ ([0-9.]+) moveto \(x\) show",ps)
        self.assertGreater(float(scripts[0]),float(base[1]))
        self.assertLess(float(scripts[1]),float(base[1]))
        import shutil
        if shutil.which("gs"):
            subprocess.run(["gs","-q","-dBATCH","-dNOPAUSE","-sDEVICE=nullpage","-"],
                           input=ps,capture_output=True,check=True)

    def test_native_page_number_dialog(self):
        ch=open_editor(self.p)
        ch.send("First")
        ch.send("\rSecond")
        ch.send("\x1bng");ch.expect("Page break before paragraph")
        ch.send("\x1bno");ch.expect("Footer text")
        ch.send("Page \t\x1b[C\t of report\r");ch.expect("Footer updated")
        save(ch)
        with zipfile.ZipFile(self.p) as z:
            styles=z.read("styles.xml")
        f=ET.fromstring(styles).find(".//style:footer/text:p/text:page-number",NS)
        self.assertEqual(f.get(f"{{{TXT}}}select-page"),"current")
        r=subprocess.run([EXE,"--postscript",str(self.p)],capture_output=True,check=True)
        self.assertEqual(r.stderr,b"")
        self.assertIn(b"(Page 1 of report) show",r.stdout)
        self.assertIn(b"(Page 2 of report) show",r.stdout)
        ch.send("\x1bno");ch.expect("Footer text")
        ch.send("\t\x1b[D\r");ch.expect("Footer updated")
        save(ch)
        with zipfile.ZipFile(self.p) as z:
            self.assertIsNone(ET.fromstring(z.read("styles.xml")).find(".//text:page-number",NS))
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        with zipfile.ZipFile(self.p) as z:
            self.assertIn(b"text:page-number",z.read("styles.xml"))
        quit_editor(ch)

    def test_marked_paragraph_properties_inherit_and_undo(self):
        prefix=CONTENT.split("<office:text>")[0].replace("<office:automatic-styles/>",
            '<office:automatic-styles><style:style style:name="Local" style:family="paragraph" style:parent-style-name="Body">'
            '<style:paragraph-properties fo:margin-left="1cm" fo:text-align="right"><style:tab-stops><style:tab-stop style:position="2cm"/></style:tab-stops></style:paragraph-properties></style:style></office:automatic-styles>')
        body='<text:p text:style-name="Local">One</text:p><text:p text:style-name="Local">Two</text:p><text:p text:style-name="Body">Three</text:p>'
        fixture(self.p,prefix+"<office:text>"+body+'</office:text></office:body></office:document-content>')
        original=xml(self.p)
        def active():
            root=ET.fromstring(xml(self.p))
            defs={st.get(f"{{{STY}}}name"):st for st in root.findall(".//style:style",NS)}
            return [defs.get(p.get(f"{{{TXT}}}style-name")) for p in root.findall(".//office:text/text:p",NS)]
        ch=open_editor(self.p,dimensions=(35,100));ch.sendcontrol("a")
        ch.send("\x1bma");ch.expect("Paragraph alignment");ch.send("j");ch.expect("Paragraph alignment applied")
        save(ch)
        styles=active()
        for st in styles:self.assertEqual(st.find("style:paragraph-properties",NS).get(f"{{{FO}}}text-align"),"justify")
        self.assertEqual(styles[0].get(f"{{{STY}}}name"),styles[1].get(f"{{{STY}}}name"))
        for st in styles[:2]:
            self.assertEqual(st.find("style:paragraph-properties",NS).get(f"{{{FO}}}margin-left"),"1cm")
            self.assertIsNotNone(st.find(".//style:tab-stop",NS))
        ch.sendcontrol("a")
        ch.send("\x1bp");ch.expect("Formatting inspector")
        ch.send("\x1b[B"*7+"r");ch.expect("Property reset to inherit")
        ch.send("\x1b");ch.expect_exact(TITLE);save(ch)
        styles=active()
        for st in styles[:2]:
            self.assertEqual(st.get(f"{{{STY}}}parent-style-name"),"Body")
            self.assertIsNone(st.find("style:paragraph-properties",NS).get(f"{{{FO}}}text-align"))
            self.assertEqual(st.find("style:paragraph-properties",NS).get(f"{{{FO}}}margin-left"),"1cm")
            self.assertIsNotNone(st.find(".//style:tab-stop",NS))
        self.assertIsNone(styles[2])
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        self.assertTrue(all(st.find("style:paragraph-properties",NS).get(f"{{{FO}}}text-align")=="justify" for st in active()))
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        self.assertEqual(xml(self.p),original)
        quit_editor(ch)

    def test_marked_property_refuses_unresolved_style_atomically(self):
        prefix=CONTENT.split("<office:text>")[0]+"<office:text>"
        fixture(self.p,prefix+'<text:p text:style-name="Body">First</text:p><text:p text:style-name="Missing">Second</text:p></office:text></office:body></office:document-content>')
        original=xml(self.p)
        ch=open_editor(self.p);ch.sendcontrol("a")
        ch.send("\x1bma");ch.expect("Paragraph alignment");ch.send("j");ch.expect("no paragraphs changed")
        save(ch);quit_editor(ch)
        self.assertEqual(xml(self.p),original)

    def test_reset_imported_character_property_preserves_other_properties(self):
        auto='<style:style style:name="AutoC" style:family="text" style:parent-style-name="OldItalic"><style:text-properties fo:font-size="18pt" fo:color="#123456" fo:font-weight="bold"/></style:style>'
        content=CONTENT.split("<office:text>")[0].replace("<office:automatic-styles/>","<office:automatic-styles>"+auto+"</office:automatic-styles>")+'<office:text><text:p><text:span text:style-name="AutoC">Text</text:span></text:p></office:text></office:body></office:document-content>'
        fixture(self.p,content)
        ch=open_editor(self.p,dimensions=(30,100))
        ch.sendcontrol("a");ch.send("\x1bp");ch.expect("Formatting inspector")
        ch.send("\t");ch.expect("Character scope")
        ch.send("\x1b[B"*2+"r");ch.expect("Property reset to inherit")
        ch.send("\x1b");ch.expect_exact(TITLE);save(ch)
        root=ET.fromstring(xml(self.p))
        span=root.find(".//office:text/text:p/text:span",NS)
        name=span.get(f"{{{TXT}}}style-name")
        style=next(st for st in root.findall(".//style:style",NS) if st.get(f"{{{STY}}}name")==name)
        self.assertEqual(style.get(f"{{{STY}}}parent-style-name"),"OldItalic")
        attrs=style.find("style:text-properties",NS).attrib
        self.assertNotIn(f"{{{FO}}}font-weight",attrs)
        self.assertEqual(attrs[f"{{{FO}}}font-size"],"18pt")
        self.assertEqual(attrs[f"{{{FO}}}color"],"#123456")
        self.assertIn(b"<em>Text</em>",subprocess.check_output([EXE,"--html",str(self.p)]))
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        self.assertEqual(xml(self.p),content.encode());quit_editor(ch)

    def test_named_style_reset_rename_delete_and_undo(self):
        styles=STYLES.replace('</office:styles>',
            '<style:style style:name="Child" style:family="paragraph" style:parent-style-name="Body"><style:paragraph-properties fo:text-align="right" fo:margin-left="1cm"/></style:style>'
            '<style:style style:name="Unused" style:family="paragraph" style:parent-style-name="Body"/>'
            '</office:styles>')
        content=CONTENT.split("<office:text>")[0]+"<office:text>"+'<text:p text:style-name="Child">One</text:p></office:text></office:body></office:document-content>'
        fixture(self.p,content,{"styles.xml":styles.encode(),"manifest.rdf":b'<rdf xmlns="urn:example"><x>unrelated</x></rdf>'})
        def saved_styles():
            with zipfile.ZipFile(self.p) as z:return ET.fromstring(z.read("styles.xml"))
        def find(name):
            return next((st for st in saved_styles().findall(".//style:style",NS) if st.get(f"{{{STY}}}name")==name),None)
        ch=open_editor(self.p,dimensions=(35,100))
        ch.send("\x1b=");ch.expect("Named paragraph styles")
        ch.send("\x1b[B"*2+"r");ch.expect("Rename style");ch.sendcontrol("u");ch.send("Report paragraph\r")
        ch.expect("Named style renamed")
        ch.send("e");ch.expect("Shared named style:")
        ch.send("\x1b[B"*7+"r");ch.expect("Reset shared property to inherit");ch.send("\x1b[C\r");ch.expect("Property reset to inherit")
        ch.send("\x1b");ch.expect("Named paragraph styles")
        ch.send("\x1b[3~");ch.expect("Delete this style if unused");ch.send("y\r");ch.expect("Style is in use or referenced")
        ch.send("\x1b[B\x1b[3~");ch.expect("Delete this style if unused");ch.send("y\r");ch.expect("Named style deleted")
        ch.send("\x1b");ch.expect_exact(TITLE);save(ch)
        child=find("Child")
        self.assertEqual(child.get(f"{{{STY}}}display-name"),"Report paragraph")
        self.assertEqual(child.get(f"{{{STY}}}parent-style-name"),"Body")
        prop=child.find("style:paragraph-properties",NS)
        self.assertIsNone(prop.get(f"{{{FO}}}text-align"))
        self.assertEqual(prop.get(f"{{{FO}}}margin-left"),"1cm")
        self.assertIsNone(find("Unused"))
        self.assertEqual(xml(self.p),content.encode())
        ch.sendcontrol("z");ch.expect("Undo");save(ch);self.assertIsNotNone(find("Unused"))
        ch.sendcontrol("y");ch.expect("Redo");save(ch);self.assertIsNone(find("Unused"))
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        self.assertEqual(find("Child").find("style:paragraph-properties",NS).get(f"{{{FO}}}text-align"),"right")
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        with zipfile.ZipFile(self.p) as z:self.assertEqual(z.read("styles.xml"),styles.encode())
        quit_editor(ch)

    def test_mark_end_at_start_of_next_paragraph_excludes_it(self):
        content=CONTENT.split("<office:text>")[0]+"<office:text>"+'<text:p text:style-name="Body">First</text:p><text:p text:style-name="Body">Second</text:p></office:text></office:body></office:document-content>'
        fixture(self.p,content)
        ch=open_editor(self.p)
        ch.send("\x1bk\x1b[1;5B")
        ch.send("\x1bma");ch.expect("Paragraph alignment");ch.send("j");ch.expect("Paragraph alignment applied")
        save(ch);quit_editor(ch)
        root=ET.fromstring(xml(self.p))
        paras=root.findall(".//office:text/text:p",NS)
        self.assertNotEqual(paras[0].get(f"{{{TXT}}}style-name"),"Body")
        self.assertEqual(paras[1].get(f"{{{TXT}}}style-name"),"Body")

    def test_reset_named_font_aliases_and_tab_set(self):
        styles=STYLES.replace('<style:paragraph-properties fo:text-align="center"/>',
            '<style:paragraph-properties fo:text-align="center" fo:margin-left="1cm"><style:tab-stops><style:tab-stop style:position="2cm"/></style:tab-stops></style:paragraph-properties>'
            '<style:text-properties style:font-name="Face" fo:font-family="Other" fo:font-weight="bold"/>')
        fixture(self.p,extra={"styles.xml":styles.encode()})
        ch=open_editor(self.p,dimensions=(35,100))
        ch.send("\x1bp");ch.expect("Formatting inspector")
        ch.send("nr");ch.expect("Reset shared property to inherit");ch.send("\x1b[C\r");ch.expect("Property reset to inherit")
        ch.send("\x1b[B"*21+"r");ch.expect("Reset shared property to inherit");ch.send("\x1b[C\r");ch.expect("Property reset to inherit")
        ch.send("\x1b");ch.expect_exact(TITLE);save(ch);quit_editor(ch)
        with zipfile.ZipFile(self.p) as z: root=ET.fromstring(z.read("styles.xml"))
        style=next(st for st in root.findall(".//style:style",NS) if st.get(f"{{{STY}}}name")=="Body")
        text=style.find("style:text-properties",NS)
        self.assertNotIn(f"{{{STY}}}font-name",text.attrib)
        self.assertNotIn(f"{{{FO}}}font-family",text.attrib)
        self.assertEqual(text.get(f"{{{FO}}}font-weight"),"bold")
        para=style.find("style:paragraph-properties",NS)
        self.assertIsNone(para.find("style:tab-stops",NS))
        self.assertEqual(para.get(f"{{{FO}}}margin-left"),"1cm")

    def test_delete_style_rejects_parent_and_extra_xml_reference(self):
        styles=STYLES.replace('</office:styles>',
            '<style:style style:name="Parent" style:family="paragraph"/>'
            '<style:style style:name="Child" style:family="paragraph" style:parent-style-name="Parent"/>'
            '<style:style style:name="External" style:family="paragraph"/>'
            '</office:styles>')
        fixture(self.p,extra={"styles.xml":styles.encode(),"extra.xml":b'<x ref="External"/>'})
        ch=open_editor(self.p,dimensions=(30,100))
        ch.send("\x1b=");ch.expect("Named paragraph styles")
        ch.send("\x1b[B"*2+"d");ch.expect("Delete this style if unused");ch.send("y\r");ch.expect("Style is in use or referenced")
        ch.send("\x1b[B"*2+"d");ch.expect("Delete this style if unused");ch.send("y\r");ch.expect("Possible style reference")
        ch.send("\x1b");ch.expect_exact(TITLE);save(ch);quit_editor(ch)
        with zipfile.ZipFile(self.p) as z:self.assertEqual(z.read("styles.xml"),styles.encode())

    def test_font_typing_and_modal_cursor_edit(self):
        ch=open_editor(self.p)
        ch.send("Before ")
        ch.send("\x1bmf");ch.expect("Custom family...")
        ch.send("c");ch.expect("Enter OK")
        ch.send("Courier Nw");ch.send("\x1b[D");ch.send("e\r")
        ch.expect("Courier New for typing")
        ch.send("After")
        save(ch);quit_editor(ch)
        root=ET.fromstring(xml(self.p))
        self.assertIn(b"Courier New",xml(self.p))
        self.assertEqual(dump(self.p).strip(),"Before After")
        self.assertEqual(root.find(".//text:span",NS).text,"After")

    def test_inspector_choice_help_and_help_page(self):
        ch=open_editor(self.p,dimensions=(24,80))
        ch.send("Text")
        ch.send("\x1bp");ch.expect("Typeface name")
        ch.send("\x1b[B"*2+"\r");ch.expect("numeric weight")
        ch.send("\x1b[B\r");ch.expect("Applied locally")
        ch.send("\x1b");ch.expect("Property applied locally")
        ch.send("\x1b[11~");ch.expect("Using Oddtext");ch.expect("Getting around")
        ch.setwinsize(20,42);ch.send("\x1b[6~");ch.expect("Using Oddtext")
        ch.send("\x1b");ch.expect_exact(TITLE)
        save(ch);quit_editor(ch)
        self.assertIn(b'fo:font-weight="bold"',xml(self.p))

    def test_formatting_diagnostics_readonly(self):
        auto = ''.join(f'<style:style style:name="{name}" style:family="text"><style:text-properties fo:font-style="italic"/></style:style>'
                       for name in ('A1','A2','Unused'))
        fragment = '<text:p><text:span text:style-name="A1">one</text:span><text:span text:style-name="A2">two</text:span></text:p>'
        fixture(self.p, CONTENT.replace('<office:automatic-styles/>','<office:automatic-styles>'+auto+'</office:automatic-styles>').replace(UNT,fragment))
        before=self.p.read_bytes()
        report=subprocess.check_output([EXE,'--diagnostics',str(self.p)],text=True)
        self.assertIn('Automatic text styles: 3',report)
        self.assertIn('Safely mergeable spans: 1',report)
        self.assertIn('Auto styles with no matching XML attribute: 1',report)
        self.assertIn('does NOT establish',report)
        ch=open_editor(self.p)
        ch.send('\x1bvi');ch.expect('Formatting diagnostics');ch.expect('Safely mergeable spans: 1')
        ch.send('\r');ch.expect_exact(TITLE)
        quit_editor(ch)
        self.assertEqual(before,self.p.read_bytes())

    def test_simple_automatic_style_reuse(self):
        auto='<style:style style:name="P1" style:family="paragraph" style:parent-style-name="Body"><style:paragraph-properties fo:text-align="left"/></style:style>'
        prefix=CONTENT.split('<office:text>')[0].replace('<office:automatic-styles/>','<office:automatic-styles>'+auto+'</office:automatic-styles>')
        content=prefix+'<office:text><text:p text:style-name="P1">Alpha</text:p><text:p text:style-name="P1">Beta</text:p></office:text></office:body></office:document-content>'
        fixture(self.p,content)
        ch=open_editor(self.p)
        for index in range(2):
            if index: ch.send('\x1b[1;5B')
            ch.send('\x1bma');ch.expect('Paragraph alignment');ch.send('j');ch.expect('Paragraph alignment applied')
        save(ch);quit_editor(ch)
        root=ET.fromstring(xml(self.p));paras=root.findall('.//text:p',NS)
        self.assertEqual(paras[0].get('{%s}style-name'%TXT),paras[1].get('{%s}style-name'%TXT))
        self.assertEqual(len(root.findall('.//style:style',NS)),2)
        self.assertIn(auto.encode(),xml(self.p))

    def test_semantic_markup_exports(self):
        prefix = CONTENT.split("<office:text>")[0] + "<office:text>"
        body = ('<text:h text:outline-level="2">Title &amp; &lt;script&gt;</text:h>'
                '<text:p>Hello <text:span text:style-name="OldItalic">café</text:span>'
                '<text:line-break/>second line <text:a xlink:href="https://example.org/?a=1&amp;b=2">safe</text:a> '
                '<text:a xlink:href="javascript:alert(1)">unsafe</text:a></text:p>'
                '<text:list><text:list-item><text:p>outer</text:p><text:list>'
                '<text:list-item><text:p>inner</text:p></text:list-item></text:list>'
                '<text:p>continuation</text:p></text:list-item><text:list-item><text:p>next</text:p></text:list-item></text:list>'
                + TABLE + OBJECT + '</office:text></office:body></office:document-content>')
        fixture(self.p, prefix + body)
        original = self.p.read_bytes()
        h = subprocess.run([EXE, '--html', str(self.p)], capture_output=True, text=True, check=True)
        root = ET.fromstring(h.stdout)
        self.assertEqual(root.find('body/h2').text, 'Title & <script>')
        self.assertEqual(root.find('body/p/em').text, 'café')
        self.assertIsNotNone(root.find('body/p/br'))
        self.assertEqual(root.find('body/p/a').get('href'), 'https://example.org/?a=1&b=2')
        self.assertNotIn('javascript:', h.stdout)
        self.assertNotIn('<script>', h.stdout)
        self.assertEqual(root.find('body/ul/li/ul/li/p').text, 'inner')
        self.assertEqual(root.find('body/ul/li/p[2]').text, 'continuation')
        self.assertEqual(root.find('body/table/tbody/tr/td/p').text, 'Keep the table')
        self.assertIn('placeholders', h.stderr)
        self.assertIn('link destinations', h.stderr)
        md = subprocess.check_output([EXE, '--markdown', str(self.p)], text=True)
        self.assertIn('## Title &amp; &lt;script&gt;', md)
        self.assertIn('<em>café</em>', md)
        self.assertIn('    - inner', md)
        self.assertIn('<table>', md)
        self.assertNotIn('javascript:', md)
        self.assertEqual(self.p.read_bytes(), original)

    def test_markup_export_live_no_overwrite(self):
        p = self.p.with_suffix('.txt')
        p.write_text('Starting text')
        ch = open_editor(p)
        ch.send('EDITED ')
        ch.send("\x1bfh"); ch.expect('Export HTML to:')
        ch.send('\r'); ch.expect('Exported HTML')
        html = p.with_suffix('.html')
        self.assertIn('EDITED Starting text', html.read_text())
        self.assertEqual(p.read_text(), 'Starting text')
        ch.send("\x1bfh"); ch.expect('Export HTML to:')
        ch.send('\r'); ch.expect('Cannot create export')
        ch.send("\x1bfk"); ch.expect('Export Markdown to:')
        ch.send('\r'); ch.expect('Exported Markdown')
        self.assertIn('EDITED Starting text', p.with_suffix('.md').read_text())
        save(ch)
        quit_editor(ch)
        self.assertEqual(p.read_text(), 'EDITED Starting text')

    def test_shared_clipboard_two_instances_style_collision_and_undo(self):
        prefix = CONTENT.split("<office:text>")[0] + "<office:text>"
        suffix = '</office:text></office:body></office:document-content>'
        styles = STYLES.replace('</office:styles>',
            '<style:style style:name="Title" style:parent-style-name="Body" style:family="paragraph">'
            '<style:text-properties fo:font-family="Palatino" fo:font-size="20pt" fo:font-weight="bold"/>'
            '</style:style></office:styles>')
        body = ('<text:h text:outline-level="2" text:style-name="Title">Chapter</text:h>'
                '<text:p text:style-name="Body">Hello <text:span text:style-name="OldItalic">café</text:span>'
                '<text:tab/>world<text:line-break/>next<text:s text:c="2"/>line</text:p>')
        fixture(self.p, prefix+body+suffix, {"styles.xml": styles.encode()})
        dest = self.p.with_name('dest.odt')
        other_styles = STYLES.replace('center','right').replace('fo:font-style="italic"', 'fo:font-weight="bold"')
        fixture(dest, prefix+'<text:p text:style-name="Body">Original</text:p><text:p/>'+suffix,
                {"styles.xml":other_styles.encode()})
        original_src = self.p.read_bytes()
        a = open_editor(self.p, dimensions=(35,110), home=self.p.parent)
        b = open_editor(dest, dimensions=(35,110), home=self.p.parent)
        try:
            a.sendcontrol('a'); a.sendcontrol("c"); a.expect('characters(?:, [0-9]+ paragraphs)? copied')
            clipboard = self.p.parent/'.oddoffice-clipboard'/'packet'
            self.assertEqual(clipboard.stat().st_mode & 0o777, 0o600)
            self.assertEqual(clipboard.parent.stat().st_mode & 0o777, 0o700)
            header, payload = clipboard.read_bytes().split(b"\n", 1)
            _, kind, _, length, rich, _ = header.split()
            self.assertEqual(kind, b"1")
            fragment = ET.fromstring(payload[int(length):])
            self.assertEqual(len(fragment.findall('.//text:h',NS)),1)
            self.assertNotIn(b'OldItalic', clipboard.read_bytes())
            b.send('\x1b[1;5F'); b.sendcontrol("v"); b.expect('Pasted [0-9]+ characters')
            b.sendcontrol('z'); b.expect('Undo')
            save(b)
            self.assertEqual(dump(dest).strip(), 'Original')
            b.sendcontrol('y'); b.expect('Redo')
            save(b)
            root = ET.fromstring(xml(dest))
            ps = root.findall('.//office:text/text:p',NS)
            hs = root.findall('.//office:text/text:h',NS)
            self.assertEqual(len(hs),1)
            self.assertEqual(hs[0].get(f'{{{TXT}}}outline-level'),'2')
            def props(node, elem):
                name = node.get(f'{{{TXT}}}style-name')
                st = next(st for st in root.findall('.//style:style',NS) if st.get(f'{{{STY}}}name')==name)
                return st.find(elem,NS).attrib
            self.assertEqual(props(hs[0], 'style:paragraph-properties')[f'{{{FO}}}text-align'],'center')
            spans = hs[0].findall('text:span',NS)
            self.assertEqual(props(spans[0],'style:text-properties')[f'{{{FO}}}font-family'],'Palatino')
            self.assertEqual(props(spans[0],'style:text-properties')[f'{{{FO}}}font-size'],'20pt')
            italic = next(sp for sp in ps[1].findall('text:span',NS) if sp.text=='café')
            self.assertEqual(props(italic,'style:text-properties')[f'{{{FO}}}font-style'],'italic')
            self.assertEqual(props(italic,'style:text-properties')[f'{{{FO}}}font-weight'],'normal')
            self.assertEqual(ps[0].get(f'{{{TXT}}}style-name'),'Body')
            self.assertIn('Hello café\tworld\nnext  line',dump(dest))
            with zipfile.ZipFile(dest) as zip:
                self.assertEqual(zip.read('styles.xml'),other_styles.encode())
            self.assertEqual(self.p.read_bytes(),original_src)
        finally:
            quit_editor(a); quit_editor(b)

    def test_shared_clipboard_plain_text_custom_bindings_and_clear(self):
        source = self.p.with_suffix('.txt')
        source.write_text('One\nTwo café',encoding='utf-8')
        dest = self.p.with_name('dest.txt')
        dest.write_text('Prefix ',encoding='utf-8')
        cfg = self.p.with_name('shared.rc')
        cfg.write_text('bind.copy-shared = Ctrl-C\nbind.paste-shared = Ctrl-V\n')
        a = open_editor(source, config=cfg, home=self.p.parent)
        b = open_editor(dest, config=cfg, home=self.p.parent)
        try:
            a.sendcontrol('a'); a.sendcontrol('c'); a.expect('characters(?:, [0-9]+ paragraphs)? copied')
            b.send('\x1b[F'); b.sendcontrol('v'); b.expect('Pasted [0-9]+ characters')
            save(b)
            self.assertEqual(dest.read_text(),'Prefix One\nTwo café')
            b.send("\x1beo"); b.expect('Clipboard cleared')
            self.assertFalse((self.p.parent/'.oddoffice-clipboard'/'packet').exists())
            b.sendcontrol('v'); b.expect('Shared clipboard empty')
        finally:
            quit_editor(a); quit_editor(b)

    def test_shared_clipboard_rejects_unsafe_or_malformed_file(self):
        source = self.p.with_suffix('.txt')
        source.write_text('Safe text')
        cfg = self.p.with_name("strict.rc"); cfg.write_text("clipboard = file\n")
        ch = open_editor(source, config=cfg, home=self.p.parent, dimensions=(35,110))
        directory = self.p.parent/'.oddoffice-clipboard'
        directory.mkdir(mode=0o700)
        file = directory/'packet'
        victim = self.p.with_name('victim')
        victim.write_text('Do not overwrite')
        file.symlink_to(victim)
        try:
            ch.sendcontrol('a'); ch.sendcontrol("c"); ch.expect('Unsafe shared clipboard file')
            self.assertEqual(victim.read_text(),'Do not overwrite')
            self.assertTrue(file.is_symlink())
            file.unlink()
            file.write_text('<invalid/>'); file.chmod(0o600)
            ch.sendcontrol("v"); ch.expect('Invalid Oddoffice clipboard packet')
            file.chmod(0o644)
            ch.sendcontrol("v"); ch.expect('Unsafe shared clipboard file')
            file.unlink()
            ch.sendcontrol('a'); ch.sendcontrol("c"); ch.expect('characters copied')
            valid = file.read_bytes()
            file.write_bytes(valid.replace(b'Safe',b'<text:s text:c="9999999"/>'))
            ch.sendcontrol("v"); ch.expect('Invalid Oddoffice clipboard packet')
            self.assertEqual(source.read_text(),'Safe text')
        finally:
            quit_editor(ch)

    def test_shared_cut_undo_and_failed_cut_retains_selection(self):
        source = self.p.with_suffix('.txt')
        source.write_text('Keep me')
        dest = self.p.with_name('dest.txt')
        dest.write_text('')
        cfg = self.p.with_name("strict.rc"); cfg.write_text("clipboard = file\n")
        a = open_editor(source, config=cfg, home=self.p.parent, dimensions=(35,110))
        b = open_editor(dest, config=cfg, home=self.p.parent, dimensions=(35,110))
        directory = self.p.parent/'.oddoffice-clipboard'
        directory.mkdir(mode=0o755)
        try:
            a.sendcontrol('a'); a.sendcontrol("x"); a.expect('Shared clipboard directory must be private')
            directory.chmod(0o700)
            # The failed cut leaves both the text and the selection intact.
            a.sendcontrol("x"); a.expect('7 characters cut')
            a.sendcontrol('z'); a.expect('Undo')
            save(a)
            self.assertEqual(source.read_text(),'Keep me')
            b.sendcontrol("v"); b.expect('Pasted 7 characters')
            save(b)
            self.assertEqual(dest.read_text(),'Keep me')
        finally:
            quit_editor(a); quit_editor(b)

    def test_unified_clipboard_last_copy_wins(self):
        prefix = CONTENT.split("<office:text>")[0] + "<office:text>"
        suffix = '</office:text></office:body></office:document-content>'
        fixture(self.p, prefix+'<text:p text:style-name="Body"><text:span text:style-name="OldItalic">Styled</text:span></text:p>'+suffix)
        dest = self.p.with_name('dest.txt')
        dest.write_text('Local ')
        a = open_editor(self.p, home=self.p.parent)
        b = open_editor(dest, home=self.p.parent)
        try:
            b.sendcontrol('a'); b.sendcontrol('c'); b.expect('characters copied')
            a.sendcontrol('a'); a.sendcontrol("c"); a.expect('characters copied')
            b.send("\x1bei"); b.expect('Pasted 6 characters')
            b.sendcontrol('v'); b.expect('StyledStyled')
            save(b)
            self.assertEqual(dest.read_text(),'Local StyledStyled')
        finally:
            a.close(force=True); b.close(force=True)

    def test_postscript_geometry_styles_and_breaks(self):
        prefix = CONTENT.split("<office:text>")[0] + "<office:text>"
        body = ('<text:p text:style-name="Body">Hello '
                '<text:span text:style-name="OldItalic">café</text:span>'
                '<text:line-break/>second line (with parentheses)</text:p>'
                '<text:p text:style-name="Break">Second page</text:p>'
                '<text:list><text:list-item><text:p>Bullet one'
                '<text:line-break/>continuation</text:p></text:list-item></text:list>')
        styles = STYLES.replace('</office:styles>',
            '<style:style style:name="Break" style:family="paragraph">'
            '<style:paragraph-properties fo:break-before="page"/>'
            '<style:text-properties fo:font-size="18pt" fo:font-weight="bold"/>'
            '</style:style></office:styles>')
        styles = styles.replace('</office:document-styles>',
            '<office:automatic-styles><style:page-layout style:name="A4">'
            '<style:page-layout-properties fo:page-width="210mm" fo:page-height="297mm" fo:margin="2cm"/>'
            '</style:page-layout></office:automatic-styles><office:master-styles>'
            '<style:master-page style:name="Standard" style:page-layout-name="A4"/>'
            '</office:master-styles></office:document-styles>')
        fixture(self.p, prefix + body + '</office:text></office:body></office:document-content>',
                {"styles.xml": styles.encode()})
        original = self.p.read_bytes()
        r = subprocess.run([EXE, "--postscript", str(self.p)], capture_output=True, check=True)
        ps = r.stdout
        self.assertIn(b"%%BoundingBox: 0 0 596 842", ps)
        self.assertIn(b"%%Pages: 2", ps)
        self.assertEqual(ps.count(b"showpage\n"), 2)
        self.assertIn(b"RW10 12.000 scalefont setfont", ps)
        self.assertIn(b"RW9 18.000 scalefont setfont", ps)
        self.assertIn(b"(caf\\351) show", ps)
        self.assertIn(b"second line \\(with parentheses\\)", ps)
        self.assertEqual(ps.count(b"(\\225) show"), 1)
        self.assertEqual(self.p.read_bytes(), original)
        self.assertEqual(r.stderr, b"")
        import shutil
        if shutil.which("gs"):
            subprocess.run(["gs", "-q", "-dBATCH", "-dNOPAUSE", "-sDEVICE=nullpage", "-"],
                           input=ps, capture_output=True, check=True)

    def test_postscript_native_tab_stops_and_decimal(self):
        import re, shutil
        prefix = CONTENT.split("<office:text>")[0] + "<office:text>"
        styles = STYLES.replace('</office:styles>',
            '<style:style style:name="Tabs" style:family="paragraph">'
            '<style:paragraph-properties style:tab-stop-distance="18pt">'
            '<style:tab-stops><style:tab-stop style:position="72pt" style:type="left" '
            'style:leader-style="dotted" style:leader-text="."/>'
            '<style:tab-stop style:position="216pt" style:type="right"/>'
            '<style:tab-stop style:position="288pt" style:type="char" style:char="."/>'
            '<style:tab-stop style:position="360pt" style:type="center"/>'
            '</style:tab-stops></style:paragraph-properties></style:style>'
            '<style:style style:name="Inherited" style:family="paragraph" style:parent-style-name="Tabs"/>'
            '</office:styles>')
        body = ('<text:p text:style-name="Inherited">A<text:tab/>Left<text:tab/>123'
                '<text:tab/>12.34<text:tab/>MM</text:p>')
        fixture(self.p, prefix + body + '</office:text></office:body></office:document-content>',
                {"styles.xml": styles.encode()})
        r = subprocess.run([EXE, "--postscript", str(self.p)], capture_output=True, check=True)
        self.assertEqual(r.stderr, b"")
        def x(word):
            return float(re.search(rb"([\d.]+) [\d.]+ moveto \(" + word + rb"\) show", r.stdout)[1])
        self.assertAlmostEqual(x(b"Left"), 144, places=2)
        self.assertAlmostEqual(x(b"123"), 288-18, places=2)
        self.assertAlmostEqual(x(b"12\\.34"), 360-12, places=2)
        self.assertAlmostEqual(x(b"MM"), 432-10.668, places=2)
        self.assertRegex(r.stdout, rb"\(\.\.\.\.+\) show")
        if shutil.which("gs"):
            subprocess.run(["gs", "-q", "-dBATCH", "-dNOPAUSE", "-sDEVICE=nullpage", "-"],
                           input=r.stdout, capture_output=True, check=True)

    def test_tab_inspector_creates_and_clones_native_nested_stops(self):
        ch = open_editor(self.p, dimensions=(35,110))
        ch.send("A")
        ch.send("\x1bp")
        ch.expect("Formatting inspector")
        ch.send("\x1b[B" * 21 + "\r")
        ch.expect_exact("Tabs (1in:L")
        ch.send("72pt:L 144pt:R:. 216pt:D,\r")
        ch.expect("Applied locally")
        ch.send("\r")
        ch.expect_exact("Tabs (1in:L")
        ch.sendcontrol("u")
        ch.send("36pt:L 180pt:C 216pt:D,\r")
        ch.expect("Applied locally")
        ch.send("\x1b")
        ch.expect("Property applied locally")
        save(ch)
        quit_editor(ch)
        root = ET.fromstring(xml(self.p))
        para = root.find(".//text:p", NS)
        name = para.get(f"{{{TXT}}}style-name")
        st = next(s for s in root.findall(".//style:style",NS) if s.get(f"{{{STY}}}name")==name)
        stops = st.findall("style:paragraph-properties/style:tab-stops/style:tab-stop", NS)
        self.assertEqual([t.get(f"{{{STY}}}position") for t in stops], ["36pt","180pt","216pt"])
        self.assertEqual([t.get(f"{{{STY}}}type") for t in stops], ["left","center","char"])
        self.assertEqual(stops[-1].get(f"{{{STY}}}char"), ",")

    def test_postscript_font_map_and_extended_metrics(self):
        import shutil
        prefix = CONTENT.split("<office:text>")[0] + "<office:text>"
        styles = STYLES.replace('</office:styles>',
            '<style:style style:name="Custom" style:family="paragraph">'
            '<style:text-properties fo:font-family="Odd Family" fo:font-weight="bold"/>'
            '</style:style><style:style style:name="Native" style:family="paragraph">'
            '<style:text-properties fo:font-family="Palatino"/></style:style></office:styles>')
        body = ('<text:p text:style-name="Custom">Mapped</text:p>'
                '<text:p text:style-name="Native">Palatino text</text:p>')
        fixture(self.p, prefix+body+'</office:text></office:body></office:document-content>',
                {"styles.xml":styles.encode()})
        cfg=self.p.with_name("font.rc")
        cfg.write_text("font_map.Odd Family = Bookman\n")
        r=subprocess.run([EXE,"--postscript",str(self.p)],capture_output=True,check=True,
                         env={**os.environ,"ODDTEXT_CONFIG":str(cfg)})
        self.assertEqual(r.stderr,b"")
        self.assertIn(b"RW17 12.000 scalefont setfont",r.stdout)
        self.assertIn(b"RW12 12.000 scalefont setfont",r.stdout)
        self.assertIn(b"/Bookman-Demi",r.stdout)
        self.assertIn(b"/Palatino-Roman",r.stdout)
        if shutil.which("gs"):
            subprocess.run(["gs","-q","-dBATCH","-dNOPAUSE","-sDEVICE=nullpage","-"],
                           input=r.stdout,capture_output=True,check=True)

    def test_postscript_pagination_and_warnings(self):
        p = self.p.with_suffix(".txt")
        p.write_text("a word " * 300 + "\n" + "line\n" * 100 + "中 and –\n", encoding="utf-8")
        r = subprocess.run([EXE, "--postscript", str(p)], capture_output=True, check=True)
        self.assertGreater(r.stdout.count(b"showpage\n"), 2)
        self.assertIn(b"Unsupported characters", r.stderr)
        self.assertIn(b"? and \\226", r.stdout)
        self.assertNotEqual(subprocess.run([EXE, "--postscript", str(p.with_name("missing.txt"))],
                                          capture_output=True).returncode, 0)
        fixture(self.p)
        r = subprocess.run([EXE, "--postscript", str(self.p)], capture_output=True, check=True)
        self.assertIn(b"rectstroke", r.stdout)
        self.assertNotIn(b"tables printed as paragraphs", r.stderr)
        self.assertIn(b"Inline objects", r.stderr)

    def pagination_fixture(self, body, extra_styles=""):
        prefix = CONTENT.split("<office:text>")[0] + "<office:text>"
        styles = STYLES.replace('</office:styles>', extra_styles + '</office:styles>').replace(
            '</office:document-styles>',
            '<office:automatic-styles><style:page-layout style:name="Small">'
            '<style:page-layout-properties fo:page-width="240pt" fo:page-height="160pt" fo:margin="20pt"/>'
            '</style:page-layout></office:automatic-styles><office:master-styles>'
            '<style:master-page style:name="Standard" style:page-layout-name="Small"/>'
            '</office:master-styles></office:document-styles>')
        fixture(self.p, prefix + body + '</office:text></office:body></office:document-content>',
                {"styles.xml": styles.encode()})
        r = subprocess.run([EXE, "--postscript", str(self.p)], capture_output=True, check=True)
        return r, r.stdout.split(b"showpage\n")[:-1]

    def test_postscript_heading_keep_next_and_break_after(self):
        r, pages = self.pagination_fixture(
            '<text:p>Filler</text:p>' * 5 +
            '<text:h text:outline-level="1">Heading kept</text:h>'
            '<text:p text:style-name="After">Following text</text:p>'
            '<text:p>Next page</text:p>',
            '<style:style style:name="After" style:family="paragraph">'
            '<style:paragraph-properties fo:break-after="page"/></style:style>')
        self.assertEqual(r.stderr, b"")
        self.assertEqual(len(pages), 3)
        self.assertNotIn(b"(Heading kept) show", pages[0])
        self.assertIn(b"(Heading kept) show", pages[1])
        self.assertIn(b"(Following text) show", pages[1])
        self.assertIn(b"(Next page) show", pages[2])

    def test_postscript_keep_next_chain_and_explicit_override(self):
        r, pages = self.pagination_fixture(
            '<text:p>Filler</text:p>' * 4 +
            '<text:p text:style-name="Keep">First title</text:p>'
            '<text:p text:style-name="Keep">Second title</text:p>'
            '<text:p>Following text</text:p>',
            '<style:style style:name="Keep" style:family="paragraph">'
            '<style:paragraph-properties fo:keep-with-next="always"/></style:style>')
        self.assertEqual(r.stderr, b"")
        self.assertEqual(len(pages), 2)
        for text in [b"First title", b"Second title", b"Following text"]:
            self.assertIn(b"(" + text + b") show", pages[1])
        r, pages = self.pagination_fixture(
            '<text:p>Filler</text:p>' * 5 +
            '<text:h text:outline-level="1" text:style-name="Auto">Heading allowed</text:h>'
            '<text:p>Following text</text:p>',
            '<style:style style:name="Auto" style:family="paragraph">'
            '<style:paragraph-properties fo:keep-with-next="auto"/></style:style>')
        self.assertIn(b"(Heading allowed) show", pages[0])
        self.assertIn(b"(Following text) show", pages[1])

    def test_postscript_heading_keep_with_table_and_inline_image(self):
        import base64
        prefix='<text:p>Filler</text:p>'*5+'<text:h text:outline-level="1">Heading kept</text:h>'
        table=('<table:table><table:table-header-rows><table:table-row><table:table-cell>'
               '<text:p>Table header</text:p></table:table-cell></table:table-row></table:table-header-rows>'
               '<table:table-row><table:table-cell><text:p>Table row</text:p></table:table-cell></table:table-row></table:table>')
        r,pages=self.pagination_fixture(prefix+table)
        self.assertEqual(r.stderr,b'')
        self.assertEqual(len(pages),2)
        self.assertNotIn(b'(Heading kept) show',pages[0])
        self.assertIn(b'(Heading kept) show',pages[1])
        self.assertIn(b'(Table header) show',pages[1])
        self.assertIn(b'(Table row) show',pages[1])
        image=('<text:p><draw:frame xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" '
               'text:anchor-type="as-char" svg:width="40pt" svg:height="20pt"><draw:image draw:mime-type="image/png">'
               '<office:binary-data>'+base64.b64encode(self.raster_png(2,1)).decode()+
               '</office:binary-data></draw:image></draw:frame></text:p>')
        r,pages=self.pagination_fixture(prefix+image)
        self.assertEqual(r.stderr,b'')
        self.assertEqual(len(pages),2)
        self.assertNotIn(b'(Heading kept) show',pages[0])
        self.assertIn(b'(Heading kept) show',pages[1])
        self.assertIn(b'%%OddtextImage: 2 1',pages[1])

    def test_postscript_widow_orphan_pagination(self):
        text = '<text:p>' + '<text:line-break/>'.join('Line %d' % i for i in range(1, 6)) + '</text:p>'
        r, pages = self.pagination_fixture(
            '<text:p>Filler<text:line-break/>Filler<text:line-break/>Filler</text:p>' + text)
        self.assertEqual(r.stderr, b"")
        self.assertEqual(len(pages), 2)
        self.assertIn(b"(Line 3) show", pages[0])
        self.assertNotIn(b"(Line 4) show", pages[0])
        self.assertIn(b"(Line 4) show", pages[1])
        self.assertIn(b"(Line 5) show", pages[1])
        r, pages = self.pagination_fixture('<text:p>Filler</text:p>' * 5 + text)
        self.assertEqual(r.stderr, b"")
        self.assertNotIn(b"(Line 1) show", pages[0])
        self.assertIn(b"(Line 1) show", pages[1])
        self.assertIn(b"(Line 5) show", pages[1])

    def test_postscript_keep_together_and_oversized_constraint(self):
        styles = ('<style:style style:name="Keep" style:family="paragraph">'
                  '<style:paragraph-properties fo:keep-together="always"/></style:style>')
        text = '<text:p text:style-name="Keep">' + '<text:line-break/>'.join('Line %d' % i for i in range(1, 6)) + '</text:p>'
        r, pages = self.pagination_fixture('<text:p>Filler</text:p>' * 3 + text, styles)
        self.assertEqual(r.stderr, b"")
        self.assertNotIn(b"(Line 1) show", pages[0])
        self.assertIn(b"(Line 5) show", pages[1])
        long = '<text:p text:style-name="Keep">' + '<text:line-break/>'.join('Line %d' % i for i in range(1, 20)) + '</text:p>'
        r, pages = self.pagination_fixture(long, styles)
        self.assertIn(b"constraints could not fit", r.stderr)
        self.assertGreater(len(pages), 1)
        for i in range(1, 20):
            self.assertEqual(r.stdout.count(("(Line %d) show" % i).encode()), 1)

    def test_pagination_inspector_writes_odf(self):
        ch = open_editor(self.p, dimensions=(30,100))
        ch.send("Paragraph")
        ch.send("\x1bp")
        ch.expect("Formatting inspector")
        ch.send("\x1b[B" * 16 + "\r")
        ch.expect("Keep with next")
        ch.expect("auto/always")
        ch.send("\x1b[B\r")
        ch.expect("Applied locally")
        ch.send("\x1b[B" * 2 + "\r")
        ch.expect("Orphan lines")
        ch.expect("1-100")
        ch.send("3\r")
        ch.expect("Applied locally")
        ch.send("\x1b")
        ch.expect("Property applied locally")
        save(ch)
        quit_editor(ch)
        root = ET.fromstring(xml(self.p))
        para = root.find(".//text:p", NS)
        name = para.get(f"{{{TXT}}}style-name")
        st = next(s for s in root.findall(".//style:style", NS) if s.get(f"{{{STY}}}name") == name)
        prop = st.find("style:paragraph-properties", NS)
        self.assertEqual(prop.get(f"{{{FO}}}keep-with-next"), "always")
        self.assertEqual(prop.get(f"{{{FO}}}orphans"), "3")

    def test_postscript_tables_and_page_furniture(self):
        prefix = CONTENT.split("<office:text>")[0] + "<office:text>"
        row = ('<table:table-row><table:table-cell><text:p>Left cell</text:p>'
               '<text:p>Second paragraph</text:p></table:table-cell>'
               '<table:table-cell><text:p>Right cell</text:p></table:table-cell></table:table-row>')
        body = ('<table:table table:name="Grid">' + row * 32 + '</table:table>'
                '<text:p>After grid</text:p>')
        styles = STYLES.replace('<office:document-styles ', '<office:document-styles xmlns:text="' + TXT + '" ')
        styles = styles.replace('</office:document-styles>',
            '<office:master-styles><style:master-page style:name="Standard">'
            '<style:header><text:p text:style-name="Body">Header</text:p></style:header>'
            '<style:footer><text:p>Page <text:page-number>99</text:page-number></text:p></style:footer>'
            '</style:master-page></office:master-styles></office:document-styles>')
        fixture(self.p, prefix + body + '</office:text></office:body></office:document-content>',
                {"styles.xml": styles.encode()})
        original = self.p.read_bytes()
        r = subprocess.run([EXE, "--postscript", str(self.p)], capture_output=True, check=True)
        ps = r.stdout
        pages = ps.count(b"showpage\n")
        self.assertGreater(pages, 1)
        self.assertEqual(ps.count(b"rectstroke"), 64)
        self.assertEqual(ps.count(b"(Left cell) show"), 32)
        self.assertEqual(ps.count(b"(Right cell) show"), 32)
        self.assertEqual(ps.count(b"(Second paragraph) show"), 32)
        self.assertEqual(ps.count(b"(Header) show"), pages)
        for i in range(1, pages + 1):
            self.assertIn(("(Page %d) show" % i).encode(), ps)
        self.assertNotIn(b"Page 99", ps)
        self.assertIn(b"(After grid) show", ps)
        self.assertEqual(self.p.read_bytes(), original)
        self.assertEqual(r.stderr, b"")
        import shutil
        if shutil.which("gs"):
            subprocess.run(["gs", "-q", "-dBATCH", "-dNOPAUSE", "-sDEVICE=nullpage", "-"],
                           input=ps, capture_output=True, check=True)

    def test_postscript_imported_table_example(self):
        import re, shutil
        example = pathlib.Path(EXE).parent / "examples" / "imported-table.odt"
        original = example.read_bytes()
        r = subprocess.run([EXE, "--postscript", str(example)], capture_output=True, check=True)
        ps = r.stdout
        self.assertEqual(r.stderr, b"")
        self.assertEqual(ps.count(b"rectstroke"), 13) # merged title + 4 x 3
        self.assertEqual(ps.count(b"showpage"), 1)
        self.assertEqual(ps.count(b"(Project checklist) show"), 1)
        self.assertEqual(ps.count(b"(\\225) show"), 2)
        boxes = re.findall(rb"([\d.]+) ([\d.]+) ([\d.]+) ([\d.]+) rectstroke", ps)
        self.assertAlmostEqual(float(boxes[0][2]), 3 * float(boxes[1][2]), places=2)
        headings = [re.search(rb"([\d.]+) ([\d.]+) moveto \(" + name + rb"\) show", ps)
                    for name in [b"Task", b"Details", b"Status"]]
        self.assertEqual(len({m[2] for m in headings}), 1)
        self.assertEqual(len({m[1] for m in headings}), 3)
        self.assertEqual(example.read_bytes(), original)
        if shutil.which("gs"):
            subprocess.run(["gs", "-q", "-dBATCH", "-dNOPAUSE", "-sDEVICE=nullpage", "-"],
                           input=ps, capture_output=True, check=True)

    def test_postscript_table_relative_width_and_vertical_alignment(self):
        import re
        prefix = CONTENT.split("<office:text>")[0] + "<office:text>"
        body = ('<table:table table:style-name="T">'
                '<table:table-column table:style-name="A"/><table:table-column table:style-name="B"/>'
                '<table:table-row table:style-name="R">'
                '<table:table-cell table:style-name="Top"><text:p>Top</text:p></table:table-cell>'
                '<table:table-cell table:style-name="Bottom"><text:p>Bottom</text:p></table:table-cell>'
                '</table:table-row></table:table>')
        styles = STYLES.replace('</office:styles>',
            f'<style:style xmlns:table="{TAB}" style:name="T" style:family="table">'
            '<style:table-properties style:rel-width="50%" table:align="center"/>'
            '</style:style><style:style style:name="A" style:family="table-column">'
            '<style:table-column-properties style:rel-column-width="1*"/></style:style>'
            '<style:style style:name="B" style:family="table-column">'
            '<style:table-column-properties style:rel-column-width="2*"/></style:style>'
            '<style:style style:name="R" style:family="table-row">'
            '<style:table-row-properties style:min-row-height="100pt"/></style:style>'
            '<style:style style:name="Top" style:family="table-cell">'
            '<style:table-cell-properties style:vertical-align="top"/></style:style>'
            '<style:style style:name="Bottom" style:family="table-cell">'
            '<style:table-cell-properties style:vertical-align="bottom"/></style:style>'
            '</office:styles>')
        fixture(self.p, prefix+body+'</office:text></office:body></office:document-content>',
                {"styles.xml": styles.encode()})
        r = subprocess.run([EXE, "--postscript", str(self.p)], capture_output=True, check=True)
        self.assertEqual(r.stderr, b"")
        boxes = [tuple(map(float,m)) for m in re.findall(
            rb"([\d.]+) ([\d.]+) ([\d.]+) ([\d.]+) rectstroke",r.stdout)]
        self.assertEqual(len(boxes),2)
        self.assertAlmostEqual(boxes[0][0],189)
        self.assertAlmostEqual(boxes[0][2],78)
        self.assertAlmostEqual(boxes[1][2],156)
        self.assertAlmostEqual(boxes[0][3],100)
        def y(word):
            return float(re.search(rb"[\d.]+ ([\d.]+) moveto \("+word+rb"\) show", r.stdout)[1])
        self.assertGreater(y(b"Top")-y(b"Bottom"),50)

    def test_postscript_vertical_span_and_covered_repeat(self):
        import re, shutil
        prefix = CONTENT.split("<office:text>")[0] + "<office:text>"
        body = ('<table:table><table:table-row>'
                '<table:table-cell table:number-columns-spanned="2" table:number-rows-spanned="2">'
                '<text:p>Vertical merge</text:p><text:p>More</text:p><text:p>Even more</text:p>'
                '<text:p>Last line</text:p></table:table-cell><table:covered-table-cell/>'
                '<table:table-cell><text:p>First right</text:p></table:table-cell></table:table-row>'
                '<table:table-row><table:covered-table-cell table:number-columns-repeated="2"/>'
                '<table:table-cell><text:p>Second right</text:p></table:table-cell></table:table-row>'
                '</table:table><text:p>After</text:p>')
        fixture(self.p, prefix + body + '</office:text></office:body></office:document-content>')
        r = subprocess.run([EXE, "--postscript", str(self.p)], capture_output=True, check=True)
        self.assertEqual(r.stderr, b"")
        ps = r.stdout
        self.assertEqual(ps.count(b"(Vertical merge) show"), 1)
        self.assertEqual(ps.count(b"rectstroke"), 3)
        boxes = [tuple(map(float, m)) for m in re.findall(
            rb"([\d.]+) ([\d.]+) ([\d.]+) ([\d.]+) rectstroke", ps)]
        self.assertAlmostEqual(boxes[0][2], 2 * boxes[1][2], places=2)
        self.assertAlmostEqual(boxes[0][3], boxes[1][3] + boxes[2][3], places=2)
        self.assertGreater(boxes[0][3], 80)
        if shutil.which("gs"):
            subprocess.run(["gs", "-q", "-dBATCH", "-dNOPAUSE", "-sDEVICE=nullpage", "-"],
                           input=ps, capture_output=True, check=True)

    def test_postscript_repeated_header_and_vertical_span_pagination(self):
        prefix = CONTENT.split("<office:text>")[0] + "<office:text>"
        header = ('<table:table-header-rows><table:table-row><table:table-cell table:number-columns-spanned="2">'
                  '<text:p>Repeated header</text:p></table:table-cell><table:covered-table-cell/>'
                  '</table:table-row></table:table-header-rows>')
        pair = ('<table:table-row><table:table-cell table:number-rows-spanned="2"><text:p>Anchor</text:p>'
                '</table:table-cell><table:table-cell><text:p>Upper</text:p></table:table-cell></table:table-row>'
                '<table:table-row><table:covered-table-cell/><table:table-cell><text:p>Lower</text:p>'
                '</table:table-cell></table:table-row>')
        fixture(self.p, prefix + '<table:table>' + header + pair * 30 + '</table:table>'
                '</office:text></office:body></office:document-content>')
        r = subprocess.run([EXE, "--postscript", str(self.p)], capture_output=True, check=True)
        self.assertEqual(r.stderr, b"")
        pages = r.stdout.split(b"showpage\n")[:-1]
        self.assertGreater(len(pages), 1)
        for page in pages:
            self.assertEqual(page.count(b"(Repeated header) show"), 1)
            self.assertEqual(page.count(b"(Upper) show"), page.count(b"(Lower) show"))
            self.assertEqual(page.count(b"(Anchor) show"), page.count(b"(Upper) show"))
        self.assertEqual(r.stdout.count(b"(Anchor) show"), 30)

    def test_postscript_cell_style(self):
        prefix = CONTENT.split("<office:text>")[0].replace('<office:automatic-styles/>',
            '<office:automatic-styles><style:style style:name="Filled" style:family="table-cell">'
            '<style:table-cell-properties fo:padding="10pt" fo:border="none" '
            'fo:border-top="2pt solid #ff0000" fo:background-color="#ccddff"/>'
            '</style:style></office:automatic-styles>') + "<office:text>"
        body = ('<table:table><table:table-row><table:table-cell table:style-name="Filled">'
                '<text:p>Styled cell</text:p></table:table-cell></table:table-row></table:table>')
        fixture(self.p, prefix + body + '</office:text></office:body></office:document-content>')
        r = subprocess.run([EXE, "--postscript", str(self.p)], capture_output=True, check=True)
        self.assertEqual(r.stderr, b"")
        self.assertIn(b"82.000", r.stdout)
        self.assertIn(b"0.800 0.867 1.000 setrgbcolor", r.stdout)
        self.assertIn(b"rectfill", r.stdout)
        self.assertIn(b"1.000 0.000 0.000 setrgbcolor 2.000 setlinewidth", r.stdout)
        self.assertNotIn(b"rectstroke", r.stdout)

    def test_postscript_complex_table_fallback(self):
        prefix = CONTENT.split("<office:text>")[0] + "<office:text>"
        # The claimed merged cell overlaps a second anchor rather than a covered slot.
        body = ('<table:table><table:table-row><table:table-cell table:number-columns-spanned="2">'
                '<text:p>Broken merge</text:p></table:table-cell><table:table-cell><text:p>Overlap</text:p>'
                '</table:table-cell></table:table-row></table:table>')
        fixture(self.p, prefix + body + '</office:text></office:body></office:document-content>')
        r = subprocess.run([EXE, "--postscript", str(self.p)], capture_output=True, check=True)
        self.assertIn(b"(Broken merge) show", r.stdout)
        self.assertIn(b"(Overlap) show", r.stdout)
        self.assertNotIn(b"rectstroke", r.stdout)
        self.assertIn(b"tables printed as paragraphs", r.stderr)

    @staticmethod
    def raster_png(width,height):
        import struct,zlib
        def chunk(tag,data):
            return (struct.pack(">I",len(data))+tag+data+
                    struct.pack(">I",zlib.crc32(tag+data)&0xffffffff))
        pixels=(b"\0"+b"\xff\0\0"*width)*height
        return (b"\x89PNG\r\n\x1a\n"+
                chunk(b"IHDR",struct.pack(">IIBBBBB",width,height,8,2,0,0,0))+
                chunk(b"IDAT",zlib.compress(pixels))+chunk(b"IEND",b""))

    def test_expanded_objects_view(self):
        svg = "urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0"
        prefix = CONTENT.split("<office:text>")[0]+"<office:text>"
        body = (f'<text:p>Before</text:p><text:p text:style-name="Body">'
                f'<draw:frame xmlns:svg="{svg}" draw:name="Frame A" '
                'svg:width="3in" svg:height="2in"><draw:image '
                'xlink:href="Pictures/example.jpg"/></draw:frame></text:p>'
                f'<text:p><draw:frame xmlns:svg="{svg}" draw:name="Sidebar" '
                'svg:width="2in" svg:height="1in"><draw:text-box>'
                '<text:p>Protected text</text:p></draw:text-box></draw:frame></text:p>'
                '<text:p>After</text:p>')
        fixture(self.p, prefix+body+"</office:text></office:body></office:document-content>")
        original = xml(self.p)
        cfg = self.p.with_name("object.rc")
        cfg.write_text("borders = ascii\nexpand_objects = on\n")
        ch = open_editor(self.p, config=cfg, dimensions=(28,90))
        self.assertIn("example.jpg", ch.before)
        self.assertIn("3 x 2 in", ch.before)
        self.assertIn("Sidebar", ch.before)
        self.assertIn("+"+"-"*34+"+", ch.before)
        ch.send("\x1bve"); ch.expect("Embedded objects compact")
        self.assertIn("[Image]", ch.before)
        self.assertIn("[Frame]", ch.before)
        ch.send("\x1bve"); ch.expect("Embedded objects expanded")
        self.assertIn("example.jpg", ch.before)
        ch.send("\x1b[B"); ch.send("\x1b[B")
        ch.send("\x1b[B")
        save(ch)
        quit_editor(ch)
        self.assertEqual(xml(self.p), original)
        cfg.write_text("borders = vt100\nexpand_objects = off\n")
        ch = open_editor(self.p, config=cfg, dimensions=(28,90))
        self.assertIn("[Image]", ch.before)
        ch.send("\x1bve"); ch.expect("Embedded objects expanded")
        self.assertIn("example.jpg", ch.before)
        self.assertIn("\x1b(0", ch.before)
        quit_editor(ch)

    def test_picture_picker_filters_and_list_selection(self):
        image=self.p.with_name('only.png')
        image.write_bytes(self.raster_png(2,1))
        self.p.with_name('not-an-image.txt').write_text("Ignore")
        ch=open_editor(self.p,dimensions=(28,90))
        ch.send("\x1bnm");ch.expect("Insert PNG/JPEG file:")
        ch.expect("PNG / JPEG files")
        ch.expect("only.png")
        self.assertNotIn("not-an-image.txt",ch.before)
        ch.send("\x1b[B\r");ch.expect("Image width")
        ch.send("\r");ch.expect("Structure updated")
        save(ch);quit_editor(ch)
        self.assertNotIn(b'office:binary-data',xml(self.p))
        with zipfile.ZipFile(self.p) as z:
            self.assertEqual(z.read('Pictures/only.png'),image.read_bytes())

    def test_picture_insert_resize_replace_remove_undo(self):
        import shutil
        first=self.p.with_name('first.png'); first.write_bytes(self.raster_png(2,1))
        second=self.p.with_name('second.png'); second.write_bytes(self.raster_png(1,2))
        svg='urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0'
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send("\x1bnm"); ch.expect('Insert PNG/JPEG file:')
        ch.send(str(first)+'\r'); ch.expect('Image width')
        ch.sendcontrol('u'); ch.send('2in\r'); ch.expect('Structure updated')
        save(ch)
        initial=xml(self.p)
        def frame():
            return ET.fromstring(xml(self.p)).find('.//draw:frame',NS)
        def data():
            node=frame().find('.//draw:image',NS)
            href=node.get(f'{{{XLINK}}}href')
            self.assertIsNotNone(href)
            self.assertIsNone(node.find('.//office:binary-data',NS))
            with zipfile.ZipFile(self.p) as z:
                entries=ET.fromstring(z.read('META-INF/manifest.xml'))
                self.assertEqual([e.get(f'{{{MAN}}}media-type') for e in entries
                                  if e.get(f'{{{MAN}}}full-path') == href],['image/png'])
                return z.read(href)
        self.assertEqual(data(),first.read_bytes())
        self.assertEqual(frame().get(f'{{{svg}}}width'),'144pt')
        self.assertEqual(frame().get(f'{{{svg}}}height'),'72pt')
        result=subprocess.run([EXE,'--postscript',str(self.p)],capture_output=True,check=True)
        self.assertEqual(result.stderr,b'')
        self.assertIn(b'%%OddtextImage: 2 1',result.stdout)
        self.assertIn(b'144.000 72.000 scale',result.stdout)
        if shutil.which('gs'):
            subprocess.run(['gs','-q','-dBATCH','-dNOPAUSE','-sDEVICE=nullpage','-'],
                           input=result.stdout,capture_output=True,check=True)
        ch.send("\x1bnm"); ch.expect('Picture properties')
        ch.send('\r'); ch.expect('Image width')
        ch.sendcontrol('u'); ch.send('3in\r'); ch.expect('Structure updated')
        save(ch)
        resized=xml(self.p)
        self.assertEqual(frame().get(f'{{{svg}}}width'),'216pt')
        self.assertEqual(frame().get(f'{{{svg}}}height'),'108pt')
        self.assertEqual(data(),first.read_bytes())
        ch.send("\x1bnm"); ch.expect('Picture properties')
        ch.send(' \r'); ch.expect('Replace with PNG/JPEG file:')
        ch.send(str(second)+'\r'); ch.expect('Image width')
        ch.sendcontrol('u'); ch.send('1in\r'); ch.expect('Structure updated')
        save(ch)
        replaced=xml(self.p)
        self.assertEqual(data(),second.read_bytes())
        self.assertEqual(frame().get(f'{{{svg}}}height'),'144pt')
        ch.send("\x1bnm"); ch.expect('Picture properties')
        ch.send('  \r'); ch.expect('Remove this image')
        ch.send(' \r'); ch.expect('Structure updated')
        save(ch); self.assertIsNone(frame())
        for expected in (replaced,resized,initial):
            ch.sendcontrol('z'); ch.expect('Undo'); save(ch)
            self.assertEqual(xml(self.p),expected)
        ch.sendcontrol('y');ch.expect('Redo');save(ch)
        self.assertEqual(xml(self.p),resized)
        quit_editor(ch)
        check=subprocess.run([EXE,'--check',str(self.p)],capture_output=True)
        self.assertEqual(check.returncode,0,check.stdout)

    def test_picture_replace_package_member_preserves_original_resource(self):
        png=self.raster_png(2,1)
        prefix=CONTENT.split("<office:text>")[0]+"<office:text>"
        frame=('<text:p><draw:frame xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" '
               'text:anchor-type="as-char" svg:width="2in" svg:height="1in" draw:name="Imported">'
               '<draw:image xlink:href="Pictures/p.png"/></draw:frame></text:p>')
        fixture(self.p,prefix+frame+'<text:p>After</text:p></office:text></office:body></office:document-content>',
                {"Pictures/p.png":png})
        new=self.p.with_name('p.png');new.write_bytes(self.raster_png(1,3))
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send("\x1bnm");ch.expect('Picture properties')
        ch.send(' \r');ch.expect('Replace with PNG/JPEG file:')
        ch.send(str(new)+'\r');ch.expect('Image width');ch.send('\r');ch.expect('Structure updated')
        save(ch);quit_editor(ch)
        with zipfile.ZipFile(self.p) as z:
            self.assertEqual(z.read('Pictures/p.png'),png)
            self.assertEqual(z.read('unknown.bin'),EXTRAS['unknown.bin'])
        node=ET.fromstring(xml(self.p)).find('.//draw:frame',NS)
        self.assertEqual(node.get(f'{{{DRAW}}}name'),'Imported')
        self.assertIsNone(node.find('.//office:binary-data',NS))
        href=node.find('.//draw:image',NS).get(f'{{{XLINK}}}href')
        self.assertEqual(href,'Pictures/p-2.png')
        with zipfile.ZipFile(self.p) as z:
            self.assertEqual(z.read(href),new.read_bytes())
            self.assertIn(b'<!-- preserve foreign manifest markup -->',z.read('META-INF/manifest.xml'))
        result=subprocess.run([EXE,'--postscript',str(self.p)],capture_output=True,check=True)
        self.assertIn(b'%%OddtextImage: 1 3',result.stdout)
        self.assertIn(b'(After) show',result.stdout)
        self.assertEqual(result.stderr,b'')

    def test_large_picture_pending_resource_recovery_undo_save(self):
        import random,struct,zlib
        def chunk(tag,data):
            return struct.pack(">I",len(data))+tag+data+struct.pack(">I",zlib.crc32(tag+data)&0xffffffff)
        rng=random.Random(123)
        pixels=b"".join(b"\0"+bytes(rng.getrandbits(8) for _ in range(512*3)) for _ in range(512))
        data=(b"\x89PNG\r\n\x1a\n"+chunk(b"IHDR",struct.pack(">IIBBBBB",512,512,8,2,0,0,0))+
              chunk(b"IDAT",zlib.compress(pixels))+chunk(b"IEND",b""))
        self.assertGreater(len(data),512*1024)
        image=self.p.with_name("large photo.png");image.write_bytes(data)
        config=self.p.with_name("picture.rc")
        config.write_text("autosave = 0\nbind.recovery = Alt-H\n")
        ch=open_editor(self.p,config=config,home=self.p.parent,dimensions=(35,110))
        ch.send("\x1bnm");ch.expect("Insert PNG/JPEG file:")
        ch.send(str(image)+"\r");ch.expect("Image width")
        ch.send("\r");ch.expect("Structure updated")
        image.unlink()  # no dependence on the source file after import
        ch.send("\x1bfp");ch.expect("Export PostScript to:")
        ch.send("\r");ch.expect("Exported PostScript")
        self.assertIn(b"%%OddtextImage: 512 512",self.p.with_suffix(".ps").read_bytes())
        ch.send("\x1bh");ch.expect("Recovery copy saved")
        recovery=list((self.p.parent/".oddtext-recovery").glob("session-*/recovery.odt"))
        self.assertEqual(len(recovery),1)
        href="Pictures/large_photo.png"
        with zipfile.ZipFile(recovery[0]) as z:
            self.assertEqual(z.read(href),data)
            self.assertLess(len(z.read("content.xml")),4096)
            self.assertIn(href.encode(),z.read("META-INF/manifest.xml"))
        self.assertFalse(self.p.exists())
        ch.sendcontrol("z");ch.expect("Undo")
        save(ch)
        with zipfile.ZipFile(self.p) as z:
            self.assertNotIn(href,z.namelist())
        ch.sendcontrol("y");ch.expect("Redo")
        save(ch)
        with zipfile.ZipFile(self.p) as z:
            self.assertEqual(z.read(href),data)
            self.assertLess(len(z.read("content.xml")),4096)
            self.assertIsNone(z.testzip())
        # A second save must not duplicate the member or manifest entry.
        save(ch);quit_editor(ch)
        with zipfile.ZipFile(self.p) as z:
            self.assertEqual(z.namelist().count(href),1)
            self.assertEqual(z.read("META-INF/manifest.xml").count(href.encode()),1)
        result=subprocess.run([EXE,"--postscript",str(self.p)],capture_output=True,check=True)
        self.assertIn(b"%%OddtextImage: 512 512",result.stdout)

    def test_picture_legacy_inline_replace_and_invalid_manifest(self):
        import base64
        prefix=CONTENT.split("<office:text>")[0]+"<office:text>"
        old=self.raster_png(2,1)
        frame=('<text:p><draw:frame xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" '
               'text:anchor-type="as-char" svg:width="2in" svg:height="1in">'
               '<draw:image draw:mime-type="image/png"><office:binary-data>'+
               base64.b64encode(old).decode()+'</office:binary-data></draw:image></draw:frame></text:p>')
        content=prefix+frame+'</office:text></office:body></office:document-content>'
        image=self.p.with_name("replacement.png");image.write_bytes(self.raster_png(1,2))
        fixture(self.p,content,{"META-INF/manifest.xml":b"<manifest/>"})
        original=self.p.read_bytes()
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send("\x1bnm");ch.expect("Picture properties")
        ch.send(" \r");ch.expect("Replace with PNG/JPEG file:")
        ch.send(str(image)+"\r");ch.expect("Image width")
        ch.send("\r");ch.expect("Cannot safely update the package manifest")
        quit_editor(ch)
        self.assertEqual(self.p.read_bytes(),original)
        fixture(self.p,content)
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send("\x1bnm");ch.expect("Picture properties")
        ch.send(" \r");ch.expect("Replace with PNG/JPEG file:")
        ch.send(str(image)+"\r");ch.expect("Image width")
        ch.send("\r");ch.expect("Structure updated")
        save(ch)
        self.assertNotIn(b"office:binary-data",xml(self.p))
        with zipfile.ZipFile(self.p) as z:
            self.assertEqual(z.read("Pictures/replacement.png"),image.read_bytes())
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        self.assertEqual(xml(self.p),content.encode())
        ch.sendcontrol("y");ch.expect("Redo");save(ch)
        self.assertNotIn(b"office:binary-data",xml(self.p))
        quit_editor(ch)

    def test_picture_reject_bad_and_oversized_data(self):
        bad=self.p.with_name('bad.png');bad.write_bytes(b'not an image')
        large=self.p.with_name('large.png');large.write_bytes(bytes(8*1024*1024+1))
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send('Text remains')
        for path,expected in ((bad,'Unsupported or corrupt PNG/JPEG'),(large,'Image must be a nonempty regular file')):
            ch.send("\x1bnm");ch.expect('Insert PNG/JPEG file:')
            ch.send(str(path)+'\r');ch.expect(expected)
        save(ch);quit_editor(ch)
        self.assertIn('Text remains',dump(self.p))
        self.assertIsNone(ET.fromstring(xml(self.p)).find('.//draw:frame',NS))
        prefix=CONTENT.split("<office:text>")[0]+"<office:text>"
        frame=('<text:p><draw:frame xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" '
               'text:anchor-type="as-char" svg:width="2in" svg:height="1in">'
               '<draw:image draw:mime-type="image/png"><office:binary-data>bad==!!!</office:binary-data>'
               '</draw:image></draw:frame></text:p>')
        fixture(self.p,prefix+frame+'</office:text></office:body></office:document-content>')
        result=subprocess.run([EXE,'--postscript',str(self.p)],capture_output=True,check=True)
        self.assertNotIn(b'%%OddtextImage:',result.stdout)
        self.assertIn(b'[Image]',result.stdout)
        self.assertIn(b'Inline objects',result.stderr)

    def test_postscript_png_embedded_alpha_and_pixels(self):
        import struct, zlib, shutil
        def chunk(tag, payload):
            return (struct.pack(">I", len(payload)) + tag + payload +
                    struct.pack(">I", zlib.crc32(tag + payload) & 0xffffffff))
        png = (b"\x89PNG\r\n\x1a\n" +
               chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 2, 8, 6, 0, 0, 0)) +
               chunk(b"IDAT", zlib.compress(b"\0\xff\0\0\xff\0\xff\0\0"
                                             b"\0\0\0\xff\x80\xff\xff\xff\xff")) +
               chunk(b"IEND", b""))
        prefix = CONTENT.split("<office:text>")[0] + "<office:text>"
        frame = ('<text:p><draw:frame xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" '
                 'text:anchor-type="as-char" svg:width="2in" svg:height="2in">'
                 '<draw:image xlink:href="Pictures/p.png"/></draw:frame></text:p>')
        fixture(self.p, prefix + frame + '<text:p>After image</text:p></office:text></office:body></office:document-content>',
                {"Pictures/p.png": png})
        original = self.p.read_bytes()
        r = subprocess.run([EXE, "--postscript", str(self.p)], capture_output=True, check=True)
        self.assertIn(b"%%LanguageLevel: 3", r.stdout)
        self.assertIn(b"%%OddtextImage: 2 2", r.stdout)
        self.assertIn(b"72.000 576.000 translate 144.000 144.000 scale", r.stdout)
        self.assertIn(b"(After image) show", r.stdout)
        self.assertEqual(r.stderr, b"")
        self.assertEqual(self.p.read_bytes(), original)
        if shutil.which("gs"):
            ppm = subprocess.run(["gs", "-q", "-dBATCH", "-dNOPAUSE", "-sDEVICE=ppmraw", "-r72", "-sOutputFile=-", "-"],
                                 input=r.stdout, capture_output=True, check=True).stdout
            data = ppm.split(b"\n", 4)[4]
            def pixel(x, y):
                k = (y * 612 + x) * 3
                return tuple(data[k:k+3])
            self.assertEqual(pixel(100, 100), (255, 0, 0))
            self.assertEqual(pixel(180, 100), (255, 255, 255))
            self.assertEqual(pixel(100, 180), (127, 127, 255))
        # A malformed PNG must not be forwarded to the printer.
        fixture(self.p, prefix + frame + '</office:text></office:body></office:document-content>',
                {"Pictures/p.png": png[:-3]})
        r = subprocess.run([EXE, "--postscript", str(self.p)], capture_output=True, check=True)
        self.assertNotIn(b"%%OddtextImage:", r.stdout)
        self.assertIn(b"[Image]", r.stdout)
        self.assertIn(b"Inline objects", r.stderr)

    def test_postscript_jpeg_level_two(self):
        import base64, shutil
        jpeg = base64.b64decode("/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBkSEw8UHRofHh0aHBwgJC4nICIsIxwcKDcpLDAxNDQ0Hyc5PTgyPC4zNDL/wAALCAAEAAQBAREA/8QAHwAAAQUBAQEBAQEAAAAAAAAAAAECAwQFBgcICQoL/8QAtRAAAgEDAwIEAwUFBAQAAAF9AQIDAAQRBRIhMUEGE1FhByJxFDKBkaEII0KxwRVS0fAkM2JyggkKFhcYGRolJicoKSo0NTY3ODk6Q0RFRkdISUpTVFVWV1hZWmNkZWZnaGlqc3R1dnd4eXqDhIWGh4iJipKTlJWWl5iZmqKjpKWmp6ipqrKztLW2t7i5usLDxMXGx8jJytLT1NXW19jZ2uHi4+Tl5ufo6erx8vP09fb3+Pn6/9oACAEBAAA/APP6/9k=")
        prefix = CONTENT.split("<office:text>")[0] + "<office:text>"
        frame = ('<text:p><draw:frame xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" '
                 'text:anchor-type="as-char" svg:width="1in" svg:height="1in">'
                 '<draw:image xlink:href="Pictures/p.jpg"/></draw:frame></text:p>')
        fixture(self.p, prefix + frame + '</office:text></office:body></office:document-content>', {"Pictures/p.jpg": jpeg})
        r = subprocess.run([EXE, "--postscript", str(self.p)], capture_output=True, check=True)
        self.assertIn(b"%%LanguageLevel: 2", r.stdout)
        self.assertIn(b"%%OddtextImage: 4 4", r.stdout)
        self.assertIn(b"/DCTDecode filter", r.stdout)
        self.assertEqual(r.stderr, b"")
        if shutil.which("gs"):
            subprocess.run(["gs", "-q", "-dBATCH", "-dNOPAUSE", "-sDEVICE=nullpage", "-"],
                           input=r.stdout, capture_output=True, check=True)

        inline=frame.replace('<draw:image xlink:href="Pictures/p.jpg"/>',
            '<draw:image draw:mime-type="image/jpeg"><office:binary-data>'+
            base64.b64encode(jpeg).decode()+'</office:binary-data></draw:image>')
        fixture(self.p,prefix+inline+'</office:text></office:body></office:document-content>')
        r=subprocess.run([EXE,'--postscript',str(self.p)],capture_output=True,check=True)
        self.assertIn(b'%%LanguageLevel: 2',r.stdout)
        self.assertIn(b'%%OddtextImage: 4 4',r.stdout)
        self.assertEqual(r.stderr,b'')

    def test_postscript_notes_same_page_and_endnotes(self):
        import shutil
        def note(i, text, kind="footnote"):
            return (f'<text:note text:id="n{i}" text:note-class="{kind}"><text:note-citation>{i}</text:note-citation>'
                    f'<text:note-body><text:p>{text}</text:p></text:note-body></text:note>')
        prefix = CONTENT.split("<office:text>")[0] + "<office:text>"
        body = ('<text:p>First' + note(1, "First footnote here") + ' reference.</text:p>' +
                '<text:p>Body text.</text:p>' * 35 + '<text:p>Second' + note(2, "Second footnote here") +
                ' reference.</text:p><text:p>Third' + note(3, "Endnote here", "endnote") + ' reference.</text:p>')
        fixture(self.p, prefix + body + '</office:text></office:body></office:document-content>')
        original = self.p.read_bytes()
        r = subprocess.run([EXE, "--postscript", str(self.p)], capture_output=True, check=True)
        pages = r.stdout.split(b"%%Page: ")[1:]
        self.assertEqual(len(pages), 3)
        self.assertIn(b"(First) show", pages[0])
        self.assertIn(b"([1] First footnote here) show", pages[0])
        self.assertIn(b"(Second) show", pages[1])
        self.assertIn(b"([2] Second footnote here) show", pages[1])
        self.assertIn(b"(Third) show", pages[1])
        self.assertIn(b"%%OddtextEndnotes", pages[2])
        self.assertIn(b"([3] Endnote here) show", pages[2])
        self.assertNotIn(b"Inline objects", r.stderr)
        self.assertEqual(self.p.read_bytes(), original)
        if shutil.which("gs"):
            subprocess.run(["gs", "-q", "-dBATCH", "-dNOPAUSE", "-sDEVICE=nullpage", "-"],
                           input=r.stdout, capture_output=True, check=True)

    def test_postscript_oversized_footnote_falls_back(self):
        prefix = CONTENT.split("<office:text>")[0] + "<office:text>"
        body = ('<text:p>Body<text:note text:id="n1" text:note-class="footnote">'
                '<text:note-citation>1</text:note-citation><text:note-body>' +
                '<text:p>Long note line.</text:p>' * 100 + '</text:note-body></text:note></text:p>')
        fixture(self.p, prefix + body + '</office:text></office:body></office:document-content>')
        r = subprocess.run([EXE, "--postscript", str(self.p)], capture_output=True, check=True)
        self.assertIn(b"%%OddtextEndnotes", r.stdout)
        self.assertNotIn(b"%%OddtextFootnotes", r.stdout)
        self.assertIn(b"footnotes moved to the end", r.stderr)
        self.assertEqual(r.stdout.count(b"Long note line.) show"), 100)

    def test_pdf_cli_and_editor_live_buffer(self):
        import shutil
        if not shutil.which("ps2pdf"):
            self.skipTest("Ghostscript unavailable")
        p = self.p.with_suffix(".txt")
        p.write_text("Original")
        result = subprocess.run([EXE, "--pdf", str(p)], capture_output=True, check=True)
        self.assertTrue(result.stdout.startswith(b"%PDF-"))
        out = p.with_suffix(".pdf")
        ch = open_editor(p)
        ch.send("X")
        ch.send("\x1bfe"); ch.expect("Export PDF to:")
        ch.send("\r"); ch.expect("Exported PDF")
        self.assertTrue(out.read_bytes().startswith(b"%PDF-"))
        if shutil.which("pdftotext"):
            text = subprocess.check_output(["pdftotext", str(out), "-"])
            self.assertIn(b"XOriginal", text)
        self.assertEqual(p.read_text(), "Original")
        before = out.read_bytes()
        ch.send("\x1bfe"); ch.expect("Export PDF to:")
        ch.send("\r"); ch.expect("Cannot create PDF")
        self.assertEqual(out.read_bytes(), before)
        ch.send("\x1bq"); ch.expect("Save changes?")
        ch.send("o"); ch.expect(pexpect.EOF); ch.close()
        self.assertEqual(p.read_text(), "Original")

    def test_print_preview_commands_and_cleanup(self):
        p = self.p.with_suffix(".txt")
        p.write_text("Original")
        config = p.with_name("config")
        script = p.with_name("viewer")
        capture = p.with_name("capture.ps")
        path = p.with_name("path")
        script.write_text('#!/bin/sh\ncp "$1" "' + str(capture) + '"\nprintf "%s" "$1" > "' + str(path) + '"\n')
        script.chmod(0o700)
        config.write_text("preview_command = " + str(script) + " %s\nprint_command = " + str(script) + " %s\n")
        ch = open_editor(p, config)
        ch.send("X")
        ch.send("\x1bfv"); ch.expect("Print preview opened in background")
        for _ in range(200):
            if path.exists() and path.read_text() and not pathlib.Path(path.read_text()).exists():break
            time.sleep(.01)
        self.assertTrue(path.exists())
        self.assertIn(b"(XOriginal) show", capture.read_bytes())
        self.assertFalse(pathlib.Path(path.read_text()).exists())
        capture.unlink()
        ch.send("\x1bft"); ch.expect("Send current buffer to printer?")
        ch.send("n\r"); ch.expect("Print cancelled")
        self.assertFalse(capture.exists())
        ch.send("\x1bft"); ch.expect("Send current buffer to printer?")
        ch.send("y\r"); ch.expect("Print command completed")
        self.assertIn(b"(XOriginal) show", capture.read_bytes())
        self.assertFalse(pathlib.Path(path.read_text()).exists())
        ch.send("\x1bq"); ch.expect("Save changes?")
        ch.send("o"); ch.expect(pexpect.EOF); ch.close()
        self.assertEqual(p.read_text(), "Original")

    def test_background_preview_keeps_snapshots_until_viewer_exits(self):
        p=self.p.with_suffix(".txt")
        p.write_text("Original")
        config=p.with_name("config")
        viewer=p.with_name("viewer")
        paths=p.with_name("paths")
        release=p.with_name("release")
        viewer.write_text('#!/bin/sh\nprintf "%s\\n" "$1" >> "'+str(paths)+'"\nwhile [ ! -f "'+str(release)+'" ]; do sleep .05; done\n')
        viewer.chmod(0o700)
        config.write_text("preview_command = "+str(viewer)+" %s\n")
        def wait_for(fn):
            for _ in range(300):
                if fn():return
                time.sleep(.01)
            self.fail("Timed out awaiting background preview")
        temp=[]
        ch=open_editor(p,config)
        try:
            ch.send("\x1bfv");ch.expect("Print preview opened in background")
            wait_for(lambda:paths.exists() and len(paths.read_text().splitlines())==1)
            temp=[pathlib.Path(x) for x in paths.read_text().splitlines()]
            self.assertIn(b"(Original) show",temp[0].read_bytes())
            ch.send("X")
            ch.send("\x1bfv");ch.expect("Print preview opened in background")
            wait_for(lambda:len(paths.read_text().splitlines())==2)
            temp=[pathlib.Path(x) for x in paths.read_text().splitlines()]
            self.assertNotEqual(temp[0],temp[1])
            self.assertIn(b"(XOriginal) show",temp[1].read_bytes())
            self.assertIn(b"(Original) show",temp[0].read_bytes())
            ch.send("\x1bq");ch.expect("Save changes?")
            ch.send("o");ch.expect(pexpect.EOF);ch.close()
            self.assertEqual(ch.exitstatus,0)
            self.assertTrue(all(x.exists() for x in temp))
            self.assertEqual(p.read_text(),"Original")
        finally:
            release.touch()
        wait_for(lambda:all(not x.exists() for x in temp))

    def test_background_preview_missing_viewer(self):
        p=self.p.with_suffix(".txt")
        p.write_text("Original")
        config=p.with_name("config")
        config.write_text("preview_command = "+str(p.with_name("nonexistent-viewer"))+" %s\n")
        before=set(pathlib.Path("/tmp").glob("oddtext-print-*"))
        ch=open_editor(p,config)
        ch.send("\x1bfv");ch.expect("Cannot run .*nonexistent-viewer")
        quit_editor(ch)
        self.assertFalse(set(pathlib.Path("/tmp").glob("oddtext-print-*"))-before)

    def test_page_setup_presets_validation_and_cancel(self):
        ch=open_editor(self.p,dimensions=(25,80))
        ch.send("Body");save(ch)
        with zipfile.ZipFile(self.p) as z: original=z.read("styles.xml")
        ch.send("\x1bfg");ch.expect("Page setup");ch.expect("Page width")
        ch.send("\x1ba\x1bo")
        ch.sendcontrol("u");ch.send("oops\r")
        ch.expect("Enter a physical length")
        ch.send("\x1ba\x1bo")
        ch.send("\t\t");ch.sendcontrol("u");ch.send("1000mm\r")
        ch.expect("margins must leave")
        ch.send("\x1b");ch.expect_exact(TITLE)
        save(ch)
        with zipfile.ZipFile(self.p) as z:self.assertEqual(z.read("styles.xml"),original)
        ch.send("\x1bfg");ch.expect("Page setup");ch.send("\x1ba\x1bo\r")
        ch.expect("Page setup updated");save(ch)
        with zipfile.ZipFile(self.p) as z: root=ET.fromstring(z.read("styles.xml"))
        props=root.find(".//style:page-layout-properties",NS)
        self.assertEqual(props.get(f"{{{FO}}}page-width"),"297mm")
        self.assertEqual(props.get(f"{{{FO}}}page-height"),"210mm")
        self.assertEqual(props.get(f"{{{FO}}}margin-left"),"1in")
        quit_editor(ch)

    def test_metadata_form_multiple_fields_locked_resize_and_undo(self):
        dc="http://purl.org/dc/elements/1.1/"
        meta=(f'<office:document-meta xmlns:office="{OFF}" xmlns:dc="{dc}">'
              '<office:meta><dc:title>Original</dc:title><dc:subject xml:lang="en">Protected</dc:subject>'
              '<dc:creator>Original author</dc:creator></office:meta></office:document-meta>').encode()
        fixture(self.p,extra={"meta.xml":meta})
        ch=open_editor(self.p,dimensions=(25,80))
        ch.send("\x1bfm");ch.expect("Document metadata");ch.expect("Protected - unchanged")
        ch.sendcontrol("u");ch.send("New title\t")
        # Tab skips the protected subject and selects description.
        ch.send("A description\t")
        ch.sendcontrol("u");ch.send("New author")
        # Shift-Tab back to description and retain staged data on resize.
        ch.send("\x1b[Z");ch.expect("A brief plain-text description")
        ch.setwinsize(10,34);ch.expect("Document metadata");ch.expect("A brief plain-text")
        ch.send("\x1b[F");ch.send("!\r");ch.expect("Metadata updated")
        ch.setwinsize(25,80);save(ch)
        with zipfile.ZipFile(self.p) as z: changed=z.read("meta.xml")
        root=ET.fromstring(changed)
        self.assertEqual(root.find(f".//{{{dc}}}title").text,"New title")
        self.assertEqual(root.find(f".//{{{dc}}}description").text,"A description!")
        self.assertEqual(root.find(f".//{{{dc}}}creator").text,"New author")
        self.assertIn(b'<dc:subject xml:lang="en">Protected</dc:subject>',changed)
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        with zipfile.ZipFile(self.p) as z:self.assertEqual(z.read("meta.xml"),meta)
        ch.sendcontrol("y");ch.expect("Redo");save(ch)
        with zipfile.ZipFile(self.p) as z:self.assertEqual(z.read("meta.xml"),changed)
        quit_editor(ch)

    def test_replace_form_cancel_and_choice_picker(self):
        ch=open_editor(self.p)
        ch.send("one one");save(ch)
        before=xml(self.p)
        ch.sendcontrol("g");ch.expect("Find and replace")
        ch.send("\r");ch.expect("Enter the text to find")
        ch.send("one\ttwo\t\x1b[14~")
        ch.expect("Scope");ch.expect("All occurrences")
        ch.send("\x1b[B\r")
        ch.send("\x1b");ch.expect_exact(TITLE)
        save(ch);self.assertEqual(xml(self.p),before)
        ch.sendcontrol("g");ch.expect("Find and replace")
        ch.send("one\ttwo\t\x1b[14~")
        ch.expect("Scope");ch.expect("All occurrences")
        ch.send("\x1b[B\r\r");ch.expect("Replaced 2; skipped 0")
        save(ch);quit_editor(ch)
        self.assertEqual(dump(self.p).strip(),"two two")

    def test_unified_clipboard_menu(self):
        ch=open_editor(self.p)
        ch.send("\x1be");ch.expect("Paste as text")
        ch.send("\x1b");ch.expect_exact("\x1b[?25h")
        quit_editor(ch)

    def test_page_setup_mouse_field_and_ok_button(self):
        ch=open_editor(self.p,dimensions=(25,80))
        ch.send("A page")
        ch.send("\x1bfg");ch.expect("Page setup");ch.expect("Bottom margin")
        # 6 rows beginning at row 10, right margin is row 13.
        ch.send("\x1b[<0;30;13M\x1b[<0;30;13m")
        ch.expect("Space from the right edge")
        ch.sendcontrol("u");ch.send("20mm")
        ch.send("\x1b[<0;5;17M\x1b[<0;5;17m")
        ch.expect("Page setup updated");save(ch);quit_editor(ch)
        with zipfile.ZipFile(self.p) as z:
            root=ET.fromstring(z.read("styles.xml"))
        props=root.find(".//style:page-layout-properties",NS)
        self.assertEqual(props.get(f"{{{FO}}}margin-right"),"20mm")

    def test_page_setup_geometry_undo(self):
        ch = open_editor(self.p)
        ch.send("A page")
        ch.send("\x1bfg"); ch.expect("Page setup")
        ch.expect("Page width")
        for i,value in enumerate(("297mm","210mm","15mm","20mm","25mm","30mm")):
            if i: ch.send("\t")
            ch.sendcontrol("u");ch.send(value)
        ch.send("\r")
        ch.expect("Page setup updated"); save(ch)
        with zipfile.ZipFile(self.p) as z:
            root = ET.fromstring(z.read("styles.xml"))
        props = root.find(".//style:page-layout-properties", NS)
        self.assertEqual(props.get("{%s}page-width" % FO), "297mm")
        self.assertEqual(props.get("{%s}margin-left" % FO), "15mm")
        self.assertEqual(props.get("{%s}print-orientation" % STY), "landscape")
        ps = subprocess.check_output([EXE, "--postscript", str(self.p)])
        self.assertIn(b"%%BoundingBox: 0 0 842 596", ps)
        ch.sendcontrol("z"); ch.expect("Undo"); save(ch)
        with zipfile.ZipFile(self.p) as z:
            root = ET.fromstring(z.read("styles.xml"))
        self.assertEqual(root.find(".//style:page-layout-properties", NS).get("{%s}page-width" % FO), "8.5in")
        quit_editor(ch)

    def test_postscript_editor_export_live_buffer(self):
        p = self.p.with_suffix(".txt")
        p.write_text("Original")
        out = p.with_suffix(".ps")
        ch = open_editor(p)
        ch.send("X")
        ch.send("\x1bfp"); ch.expect("Export PostScript to:")
        ch.send("\r"); ch.expect("Exported PostScript")
        self.assertIn(b"(XOriginal) show", out.read_bytes())
        self.assertEqual(p.read_text(), "Original")
        ch.send("\x1bfp"); ch.expect("Export PostScript to:")
        ch.send("\r"); ch.expect("Cannot create PostScript")
        ch.send("\x1bq"); ch.expect("Save changes?")
        ch.send("o"); ch.expect(pexpect.EOF); ch.close()
        self.assertEqual(p.read_text(), "Original")

    def test_metadata_preservation_undo_and_redo(self):
        meta = (f'<office:document-meta xmlns:office="{OFF}" xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:m="urn:oasis:names:tc:opendocument:xmlns:meta:1.0"><office:meta><m:generator>Other</m:generator><dc:title>Old</dc:title><m:user-defined m:name="private">Keep</m:user-defined></office:meta></office:document-meta>').encode()
        fixture(self.p,extra={"meta.xml":meta})
        ch=open_editor(self.p)
        ch.send("\x1bfm");ch.expect("Document metadata");ch.expect("Title");ch.sendcontrol("u");ch.send("New & better\r");ch.expect("Metadata updated");save(ch)
        with zipfile.ZipFile(self.p) as z:
            changed=z.read("meta.xml")
            self.assertIn(b"New &amp; better",changed)
            self.assertIn(b'<m:user-defined m:name="private">Keep</m:user-defined>',changed)
            self.assertEqual(z.read("content.xml"),CONTENT.encode())
            self.assertEqual(z.read("unknown.bin"),EXTRAS["unknown.bin"])
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        with zipfile.ZipFile(self.p) as z:self.assertEqual(z.read("meta.xml"),meta)
        ch.sendcontrol("y");ch.expect("Redo");save(ch)
        with zipfile.ZipFile(self.p) as z:self.assertEqual(z.read("meta.xml"),changed)
        quit_editor(ch)

    def test_metadata_new_document(self):
        ch=open_editor(self.p)
        ch.send("\x1bfm");ch.expect("Document metadata");ch.expect("Title");ch.send("Title & text\r");ch.expect("Metadata updated");save(ch)
        with zipfile.ZipFile(self.p) as z:
            root=ET.fromstring(z.read("meta.xml"));self.assertEqual(root.find(".//{http://purl.org/dc/elements/1.1/}title").text,"Title & text")
        quit_editor(ch)

    def test_contents_insert_refresh_undo(self):
        content=CONTENT.split("<office:text>")[0]+"<office:text>"+(
            '<text:p>Intro</text:p><text:h text:outline-level="1">Alpha &amp; beta</text:h>'
            '<text:h text:outline-level="2">Details</text:h><text:h text:outline-level="4">Too deep</text:h>'
            '</office:text></office:body></office:document-content>')
        fixture(self.p,content)
        ch=open_editor(self.p)
        ch.send("\x1bnc");ch.expect("Contents depth");ch.send("\r");ch.expect("Contents inserted: 2 headings");save(ch)
        first=xml(self.p);root=ET.fromstring(first);toc=root.find(".//text:table-of-content",NS)
        self.assertIsNotNone(toc);self.assertEqual(len(toc.findall(".//text:table-of-content-entry-template",NS)),3)
        self.assertIn(b"Alpha",first);self.assertIn(b"Details",first)
        self.assertNotIn(b"Too deep",ET.tostring(toc))
        self.assertIn("[p: read-only] Alpha & beta",dump(self.p))
        ch.send("\x1bnc");ch.expect("Contents already current")
        ch.send("\x1b[1;5B");ch.send("New ")
        ch.send("\x1bnc");ch.expect("Contents refreshed: 2 headings");save(ch)
        self.assertIn("[p: read-only] New Alpha & beta",dump(self.p))
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        self.assertEqual(xml(self.p),first)
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        self.assertEqual(xml(self.p),content.encode());quit_editor(ch)

    def test_phase4_section_columns_native_and_undo(self):
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send("First\rSecond\rThird\rFourth")
        ch.sendcontrol("a")
        ch.send("\x1bmm");ch.expect("Section name");ch.sendcontrol("u");ch.send("TwoCol\r")
        ch.expect("Section columns");ch.send("\r");ch.expect("Section columns updated")
        save(ch)
        root=ET.fromstring(xml(self.p))
        sec=root.find(".//text:section",NS)
        self.assertEqual(sec.get(f"{{{TXT}}}name"),"TwoCol")
        self.assertEqual(len(sec.findall("text:p",NS)),4)
        name=sec.get(f"{{{TXT}}}style-name")
        st=next(st for st in root.findall(".//style:style",NS) if st.get(f"{{{STY}}}name")==name)
        col=st.find("style:section-properties/style:columns",NS)
        self.assertEqual(col.get(f"{{{FO}}}column-count"),"2")
        self.assertEqual(col.get(f"{{{FO}}}column-gap"),"0.2in")
        ps=subprocess.check_output([EXE,"--postscript",str(self.p)])
        import re
        coords={label:tuple(map(float,xy)) for label,xy in
            [(m[2].decode(),m[:2]) for m in re.findall(rb"([0-9.]+) ([0-9.]+) moveto \((First|Second|Third|Fourth)\) show",ps)]}
        self.assertEqual(len(coords),4)
        self.assertGreater(coords["Third"][0],coords["First"][0]+100)
        self.assertAlmostEqual(coords["First"][1],coords["Third"][1],places=2)
        ch.send("\x1bmm");ch.expect("Section columns")
        ch.sendcontrol("u");ch.send("1\r");ch.expect("Section columns updated");save(ch)
        ps=subprocess.check_output([EXE,"--postscript",str(self.p)])
        self.assertIn(b"72.000",ps)
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        restored=ET.fromstring(xml(self.p))
        self.assertEqual(restored.find(".//text:section",NS).get(f"{{{TXT}}}style-name"),name)
        quit_editor(ch)

    def test_phase4_imported_multicolumn_preserves_and_flows(self):
        prefix=CONTENT.split("<office:text>")[0].replace("<office:automatic-styles/>",
            '<office:automatic-styles><style:style style:name="Cols" style:family="section"><style:section-properties><style:columns fo:column-count="2" fo:column-gap="0.25in"/></style:section-properties></style:style></office:automatic-styles>')
        body='<text:p>Before</text:p><text:section text:name="Columns" text:style-name="Cols">'+''.join(f'<text:p>Column item {i}</text:p>' for i in range(110))+'</text:section><text:p>After</text:p>'
        fixture(self.p,prefix+"<office:text>"+body+"</office:text></office:body></office:document-content>")
        original=xml(self.p)
        ps=subprocess.check_output([EXE,"--postscript",str(self.p)])
        self.assertIn(b"(Before) show",ps)
        self.assertIn(b"(After) show",ps)
        self.assertIn(b"(Column item 109) show",ps)
        import re
        pages=re.findall(rb"%%Page: (\d+) ",ps)
        self.assertGreater(len(pages),1)
        self.assertLess(len(pages),4)
        xs={float(x) for x in re.findall(rb"([0-9.]+) [0-9.]+ moveto \(Column item \d+\) show",ps)}
        self.assertEqual(len(xs),2)
        self.assertEqual(xml(self.p),original)

    def test_phase4_explicit_column_break_and_following_text(self):
        prefix=CONTENT.split("<office:text>")[0].replace("<office:automatic-styles/>",
            '<office:automatic-styles><style:style style:name="Cols" style:family="section"><style:section-properties text:dont-balance-text-columns="true"><style:columns fo:column-count="2" fo:column-gap="0.25in"/></style:section-properties></style:style><style:style style:name="Break" style:family="paragraph"><style:paragraph-properties fo:break-before="column"/></style:style></office:automatic-styles>')
        body='<text:p>Before</text:p><text:section text:name="Columns" text:style-name="Cols"><text:p>Left</text:p><text:p text:style-name="Break">Right</text:p></text:section><text:p>After</text:p>'
        fixture(self.p,prefix+"<office:text>"+body+"</office:text></office:body></office:document-content>")
        ps=subprocess.check_output([EXE,"--postscript",str(self.p)])
        import re
        coords={m[2].decode():tuple(map(float,m[:2])) for m in re.findall(rb"([0-9.]+) ([0-9.]+) moveto \((Before|Left|Right|After)\) show",ps)}
        self.assertEqual(len(coords),4)
        self.assertGreater(coords["Right"][0],coords["Left"][0]+100)
        self.assertAlmostEqual(coords["Left"][1],coords["Right"][1],places=2)
        self.assertEqual(coords["Before"][0],coords["After"][0])
        self.assertLess(coords["After"][1],coords["Right"][1])
        import shutil
        if shutil.which("gs"):
            subprocess.run(["gs","-q","-dBATCH","-dNOPAUSE","-sDEVICE=nullpage","-"],input=ps,capture_output=True,check=True)

    def test_phase4_complex_section_style_protected(self):
        prefix=CONTENT.split("<office:text>")[0].replace("<office:automatic-styles/>",
            '<office:automatic-styles><style:style style:name="Unequal" style:family="section"><style:section-properties><style:columns fo:column-count="2"><style:column style:rel-width="1*"/><style:column style:rel-width="2*"/></style:columns></style:section-properties></style:style></office:automatic-styles>')
        fixture(self.p,prefix+'<office:text><text:section text:name="Complex" text:style-name="Unequal"><text:p>Text</text:p></text:section></office:text></office:body></office:document-content>')
        original=xml(self.p)
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send("\x1bmm");ch.expect("Complex imported section style preserved")
        save(ch);quit_editor(ch)
        self.assertEqual(xml(self.p),original)

    def test_section_wrap_and_undo(self):
        content=CONTENT.split("<office:text>")[0]+"<office:text>"+(
            '<text:p text:style-name="Body">Alpha</text:p><text:p>Beta</text:p>'
            '<text:p>Outside</text:p></office:text></office:body></office:document-content>')
        fixture(self.p,content)
        ch=open_editor(self.p)
        ch.send("\x1bk\x1b[1;5B\x1b[1;5B")
        ch.send("\x1bns")
        ch.expect("Section name:")
        ch.send("Part & one\r")
        ch.expect("Section inserted")
        save(ch)
        root=ET.fromstring(xml(self.p));sec=root.find(".//text:section",NS)
        self.assertEqual(sec.get("{%s}name"%TXT),"Part & one")
        self.assertEqual([p.text for p in sec.findall("text:p",NS)],["Alpha","Beta"])
        self.assertIn(b'<text:p text:style-name="Body">Alpha</text:p><text:p>Beta</text:p>',xml(self.p))
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        self.assertEqual(xml(self.p),content.encode());quit_editor(ch)

    def test_note_insert_edit_remove_and_image_placeholder(self):
        content=CONTENT.split("<office:text>")[0]+"<office:text>"+(
            '<text:p>Alpha</text:p><text:p>Beta</text:p>'+OBJECT+
            '</office:text></office:body></office:document-content>')
        fixture(self.p,content)
        self.assertIn("Before [Image] after",dump(self.p))
        ch=open_editor(self.p)
        ch.send("\x1b[F\x1bnf");ch.expect("Footnote text:")
        ch.send("Note &  more\r");ch.expect("Footnote inserted")
        save(ch)
        root=ET.fromstring(xml(self.p));note=root.find(".//text:note",NS)
        self.assertEqual(note.get("{%s}note-class"%TXT),"footnote")
        self.assertEqual(note.find("text:note-citation",NS).text,"1")
        self.assertIn(b'Note',xml(self.p));self.assertIn(b'&amp;',xml(self.p))
        self.assertIn("Alpha[Footnote]",dump(self.p))
        ch.send("\x1bnf");ch.expect("Footnote text:");ch.sendcontrol("u");ch.send("Changed\r");ch.expect("Note updated");save(ch)
        self.assertIn(b'>Changed</text:p>',xml(self.p))
        ch.send("\x1bnf");ch.expect("Footnote text:");ch.sendcontrol("u");ch.send("\r");ch.expect("Remove this note");ch.send("y\r");ch.expect("Note removed");save(ch)
        self.assertIsNone(ET.fromstring(xml(self.p)).find(".//text:note",NS))
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        self.assertIn(b'>Changed</text:p>',xml(self.p))
        ch.send("\x1b[1;5B\x1bn e".replace(" ",""));ch.expect("Endnote text:");ch.send("End note\r");ch.expect("Endnote inserted");save(ch)
        self.assertIn(b'text:note-class="endnote"',xml(self.p));self.assertIn(OBJECT.encode(),xml(self.p))
        with zipfile.ZipFile(self.p) as z:self.assertEqual(z.read("Pictures/p.png"),EXTRAS["Pictures/p.png"])
        quit_editor(ch)

    def test_inline_objects_surrounding_text_and_undo(self):
        link='<text:a xlink:href="https://example.org" xlink:type="simple">link</text:a>'
        note='<text:note text:id="n1" text:note-class="footnote"><text:note-citation>1</text:note-citation><text:note-body><text:p>Note</text:p></text:note-body></text:note>'
        frame='<draw:frame><draw:image xlink:href="Pictures/p.png"/></draw:frame>'
        para='<text:p>A '+link+note+frame+frame+' Z</text:p>'
        content=CONTENT.split("<office:text>")[0]+"<office:text>"+para+'</office:text></office:body></office:document-content>'
        fixture(self.p,content)
        ch=open_editor(self.p)
        ch.send("X")
        ch.send("\x1b[FY")
        save(ch)
        data=xml(self.p)
        self.assertIn(b'XA',data);self.assertIn(b'ZY',data)
        self.assertEqual(data.count(frame.encode()),2)
        self.assertIn(link.encode(),data);self.assertIn(note.encode(),data)
        ch.send("\x1b[H"+"\x1b[C"*4+"!")
        ch.expect("Protected inline object")
        ch.send("\x1b[C\x1b[3~");ch.expect("Protected inline object")
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        self.assertNotIn(b'ZY',xml(self.p));self.assertIn(link.encode(),xml(self.p))
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        self.assertEqual(xml(self.p),content.encode());quit_editor(ch)

    def test_header_footer_create_edit_remove_and_undo(self):
        ch=open_editor(self.p);ch.send("Body text")
        ch.send("\x1bni");ch.expect("Header text")
        ch.send("Report &  title\r");ch.expect("Header updated")
        ch.send("\x1bno");ch.expect("Footer text")
        ch.send("Private\r");ch.expect("Footer updated");save(ch)
        with zipfile.ZipFile(self.p) as z: styles=z.read("styles.xml")
        root=ET.fromstring(styles);master=root.find(".//style:master-page",NS)
        self.assertIn(b'Report',styles);self.assertIn(b'&amp;',styles)
        self.assertEqual(master.find("style:footer/text:p",NS).text,"Private")
        self.assertIsNotNone(root.find(".//style:page-layout-properties",NS))
        ch.send("\x1bni");ch.expect("Header text");ch.sendcontrol("u")
        ch.send("Revised\r");ch.expect("Header updated");save(ch)
        with zipfile.ZipFile(self.p) as z:self.assertIn(b'Revised',z.read("styles.xml"))
        ch.send("\x1bno");ch.expect("Footer text");ch.sendcontrol("u");ch.send("\r");ch.expect("Footer removed");save(ch)
        with zipfile.ZipFile(self.p) as z:self.assertIsNone(ET.fromstring(z.read("styles.xml")).find(".//style:footer",NS))
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        with zipfile.ZipFile(self.p) as z:self.assertIn(b'Private',z.read("styles.xml"))
        quit_editor(ch)

    def test_complex_header_is_preserved(self):
        styles=STYLES.replace('</office:document-styles>', '<office:master-styles><style:master-page style:name="Standard"><style:header><text:p xmlns:text="'+TXT+'"><text:page-number text:select-page="previous"/></text:p></style:header></style:master-page></office:master-styles></office:document-styles>')
        fixture(self.p,extra={"styles.xml":styles.encode()})
        ch=open_editor(self.p);ch.send("\x1bni");ch.expect("original preserved");save(ch);quit_editor(ch)
        with zipfile.ZipFile(self.p) as z:self.assertEqual(z.read("styles.xml"),styles.encode())

    def test_named_style_status_and_page_break(self):
        content=CONTENT.split("<office:text>")[0]+"<office:text>"+(
            '<text:p text:style-name="Body"><text:span text:style-name="OldItalic">Alpha</text:span></text:p>'
            '<text:p text:style-name="Body">Beta</text:p></office:text></office:body></office:document-content>')
        styles=STYLES.replace('style:name="Body"','style:name="Body" style:display-name="Report Body"').replace('style:name="OldItalic"','style:name="OldItalic" style:display-name="Emphasis"')
        fixture(self.p,content,{"styles.xml":styles.encode()})
        ch=open_editor(self.p)
        ch.sendcontrol("l")
        ch.expect("P:Report Body C:Emphasis")
        ch.send("\x1bn"+"g")
        ch.expect("Page break before paragraph")
        ch.sendcontrol("l")
        ch.expect("--- Page break ---")
        ch.expect(r"P:Report Body\*")
        save(ch)
        self.assertIn(b'fo:break-before="page"',xml(self.p))
        ch.send("\x1bn"+"g")
        ch.expect("Page break removed")
        save(ch)
        root=ET.fromstring(xml(self.p))
        para=root.find(".//text:p",NS)
        style=root.find(".//style:style[@style:name='%s']"%para.get("{%s}style-name"%TXT),NS)
        self.assertEqual(style.find("style:paragraph-properties",NS).get("{%s}break-before"%FO),"auto")
        ch.sendcontrol("z")
        ch.expect("Undo")
        save(ch)
        self.assertIn(b'fo:break-before="page"',xml(self.p))
        ch.send("\x1b[F\r")
        ch.send("New paragraph")
        save(ch)
        root=ET.fromstring(xml(self.p))
        paras=root.findall(".//text:p",NS)
        newstyle=root.find(".//style:style[@style:name='%s']"%paras[1].get("{%s}style-name"%TXT),NS)
        self.assertEqual(newstyle.find("style:paragraph-properties",NS).get("{%s}break-before"%FO),"auto")
        quit_editor(ch)

    def test_hyperlink_insert_and_undo(self):
        content=CONTENT.split("<office:text>")[0]+"<office:text>"+(
            '<text:p text:style-name="Body">Alpha beta</text:p>'
            '<text:p>Other</text:p></office:text></office:body></office:document-content>')
        fixture(self.p,content)
        ch=open_editor(self.p)
        ch.send("\x1bk"+"\x1b[1;5C")
        ch.send("\x1bn"+"h")
        ch.expect("Hyperlink target")
        ch.send("https://example.org/?a=1&b=2\r")
        ch.expect("Hyperlink inserted")
        save(ch)
        root=ET.fromstring(xml(self.p))
        link=root.find(".//text:a",NS)
        self.assertIsNotNone(link)
        self.assertEqual(link.get("{%s}href"%XLINK),"https://example.org/?a=1&b=2")
        self.assertEqual("".join(link.itertext()).strip(),"Alpha")
        ch.send("\x1b[C"+"X")
        ch.expect("Protected inline object")
        ch.sendcontrol("z")
        ch.expect("Undo")
        save(ch)
        self.assertEqual(xml(self.p),content.encode())
        ch.send("\x1bn"+"h")
        ch.expect("Hyperlink target")
        ch.send("https://example.org/\t")
        ch.send("Visit\r")
        ch.expect("Hyperlink inserted")
        save(ch)
        self.assertIn(b'>Visit</text:a>',xml(self.p))
        ch.send("\x1bn"+"h")
        ch.expect("Edit hyperlink")
        ch.sendcontrol("u")
        ch.send("https://example.org/new\r")
        ch.expect("Hyperlink updated")
        save(ch)
        link=ET.fromstring(xml(self.p)).find(".//text:a",NS)
        self.assertEqual(link.get("{%s}href"%XLINK),"https://example.org/new")
        self.assertEqual("".join(link.itertext()),"Visit")
        quit_editor(ch)

    def test_named_styles_create_edit_apply_and_undo(self):
        content=CONTENT.split("<office:text>")[0]+"<office:text>"+(
            '<text:p text:style-name="Body">First</text:p>'
            '<text:p text:style-name="Body">Second</text:p>'
            '</office:text></office:body></office:document-content>')
        fixture(self.p, content)
        ch=open_editor(self.p)
        ch.sendcontrol("a")
        ch.send("\x1b=")
        ch.expect("Named paragraph styles")
        ch.send("n")
        ch.expect("New style name")
        ch.send("Report Body\t\x1b[14~")
        ch.expect("Parent style");ch.expect("Body")
        ch.send("\x1b[B\r\r")
        ch.expect("Named style created; E edits, Enter applies")
        ch.send("e")
        ch.expect("Shared named style:")
        ch.send("\x1b[B\r")
        ch.expect("Font size")
        ch.send("c")
        ch.sendcontrol("u")
        ch.send("13pt\r")
        ch.expect("Change shared style everywhere")
        ch.send("\x1b[C\r")
        ch.expect("Shared named style updated")
        ch.send("\x1b")
        ch.expect("Named paragraph styles")
        ch.send("\r")
        ch.expect("Paragraph style applied")
        save(ch)
        with zipfile.ZipFile(self.p) as z:
            styles=z.read("styles.xml")
            root=ET.fromstring(z.read("content.xml"))
            self.assertIn(b'style:parent-style-name="Body"',styles)
            self.assertIn(b'13pt',styles)
            self.assertIn(b'style:display-name="Report Body"',styles)
            self.assertEqual([p.get("{%s}style-name"%TXT) for p in root.findall(".//text:p",NS)], ["Report_20_Body"]*2)
            self.assertEqual(z.read("unknown.bin"),EXTRAS["unknown.bin"])
        ch.sendcontrol("z")
        ch.expect("Undo")
        save(ch)
        self.assertNotIn(b'Report_20_Body',xml(self.p))
        ch.sendcontrol("z")
        ch.expect("Undo")
        ch.sendcontrol("z")
        save(ch)
        with zipfile.ZipFile(self.p) as z:
            self.assertEqual(z.read("styles.xml"),STYLES.encode())
        ch.sendcontrol("y")
        ch.expect("Redo")
        save(ch)
        with zipfile.ZipFile(self.p) as z:
            self.assertIn(b'Report_20_Body',z.read("styles.xml"))
        quit_editor(ch)

    def test_named_character_styles_and_semantic_heading(self):
        content=CONTENT.split("<office:text>")[0]+"<office:text>"+(
            '<text:p text:style-name="Body">Alpha beta</text:p>'
            '</office:text></office:body></office:document-content>')
        fixture(self.p, content)
        ch=open_editor(self.p)
        ch.send("\x1b0")
        ch.expect("Outline level")
        ch.sendcontrol("u")
        ch.send("7\r")
        ch.expect("Heading level changed")
        ch.sendcontrol("a")
        ch.send("\x1b=\t")
        ch.expect("Named character styles")
        ch.send("\x1b[Bn")
        ch.expect("New style name")
        ch.send("Emphasis\r")
        ch.expect("Named style created; E edits, Enter applies")
        ch.send("\r")
        ch.expect("Character style applied")
        save(ch)
        root=ET.fromstring(xml(self.p))
        h=root.find(".//text:h",NS)
        self.assertEqual(h.get("{%s}outline-level"%TXT),"7")
        self.assertEqual(h.get("{%s}style-name"%TXT),"Body")
        span=h.find("text:span",NS)
        self.assertEqual(span.get("{%s}style-name"%TXT),"Emphasis")
        self.assertEqual(span.text,"Alpha")
        self.assertEqual(span.find("text:s",NS).tail,"beta")
        with zipfile.ZipFile(self.p) as z:
            self.assertIn(b'style:parent-style-name="OldItalic"',z.read("styles.xml"))
        ch.send("\x1b=\t\x1b[B\x1b[B\r")
        ch.expect("Character style applied")
        save(ch)
        self.assertEqual(len(ET.fromstring(xml(self.p)).findall(".//text:span",NS)),1)
        ch.send("\x1b0")
        ch.expect("Outline level")
        ch.sendcontrol("u")
        ch.send("0\r")
        ch.expect("Heading level changed")
        save(ch)
        self.assertIsNotNone(ET.fromstring(xml(self.p)).find(".//text:p",NS))
        ch.sendcontrol("a")
        ch.send("\x1b=\t\r")
        ch.expect("Character formatting cleared")
        save(ch)
        self.assertEqual(len(ET.fromstring(xml(self.p)).findall(".//text:span",NS)),0)
        quit_editor(ch)

    def test_named_style_in_selfclosing_group(self):
        style=f'<office:document-styles xmlns:office="{OFF}"><office:styles/></office:document-styles>'
        fixture(self.p,CONTENT,extra={"styles.xml":style.encode()})
        ch=open_editor(self.p)
        ch.send("\x1b=n")
        ch.expect("New style name")
        ch.send("Fresh\r")
        ch.expect("Named style created; E edits, Enter applies")
        ch.send("\x1b")
        ch.expect("Named style created")
        save(ch)
        with zipfile.ZipFile(self.p) as z:
            root=ET.fromstring(z.read("styles.xml"))
            self.assertEqual(root.find(".//style:style",NS).get("{%s}name"%STY),"Fresh")
        quit_editor(ch)

    def test_indent_outdent_join_and_remove_single_bullet(self):
        content = self.list_fixture()
        ch = open_editor(self.p)
        ch.send("\x1b[B\x1b>")
        ch.expect("Structure updated")
        save(ch)
        root=ET.fromstring(xml(self.p))
        self.assertEqual(root.find('.//text:list-item/text:list/text:list-item/text:p',NS).text,'Second')
        ch.send("\x1b[B\x1b>")
        ch.expect("Structure updated")
        save(ch)
        root=ET.fromstring(xml(self.p))
        self.assertEqual([p.text for p in root.findall('.//text:list-item/text:list/text:list-item/text:p',NS)],['Second','Third'])
        ch.send("\x1b[A\x1b<")
        ch.expect("Structure updated")
        save(ch)
        root=ET.fromstring(xml(self.p))
        self.assertEqual(root.find('.//text:list-item/text:list/text:list-item/text:p',NS).text,'Third')
        self.assertEqual(dump(self.p),'First\nSecond\nThird\n')
        ch.send("\x1b[B\x1b<")
        ch.expect("Structure updated")
        save(ch)
        ch.send("\x1b<")
        ch.expect("Structure updated")
        save(ch)
        root=ET.fromstring(xml(self.p))
        self.assertEqual(root.find('.//office:text/text:p',NS).text,'Third')
        ch.send("\x1b[1;5A\x7f")
        ch.expect("Structure updated")
        save(ch)
        self.assertEqual(dump(self.p),'FirstSecond\nThird\n')
        ch.sendcontrol('z'); ch.expect('Undo')
        save(ch)
        self.assertEqual(dump(self.p),'First\nSecond\nThird\n')
        quit_editor(ch)

    def test_empty_enter_exits_list(self):
        content=self.list_fixture().replace('Second','')
        fixture(self.p,content)
        ch=open_editor(self.p)
        ch.send('\x1b[B\r');ch.expect('Structure updated')
        save(ch);quit_editor(ch)
        root=ET.fromstring(xml(self.p))
        self.assertEqual(len(root.findall('.//office:text/text:list',NS)),2)
        self.assertIsNotNone(root.find('.//office:text/text:p',NS))
        self.assertEqual(dump(self.p),'First\n\nThird\n')

    def test_join_lists_across_empty_incompatible_paragraph(self):
        content=self.list_fixture().replace('<text:p>Second</text:p>','<text:p text:style-name="Body"/>')
        fixture(self.p,content)
        ch=open_editor(self.p)
        ch.send('\x1b[B\r');ch.expect('Structure updated')
        save(ch)
        self.assertEqual(len(ET.fromstring(xml(self.p)).findall('.//office:text/text:list',NS)),2)
        ch.send('\x7f');ch.expect('Structure updated')
        save(ch)
        root=ET.fromstring(xml(self.p))
        self.assertEqual(len(root.findall('.//office:text/text:list',NS)),1)
        self.assertEqual([p.text for p in root.findall('.//text:list-item/text:p',NS)],['First','Third'])
        ch.sendcontrol('z');ch.expect('Undo');save(ch)
        self.assertEqual(dump(self.p),'First\n\nThird\n')
        ch.sendcontrol('y');ch.expect('Redo');save(ch)
        self.assertEqual(dump(self.p),'First\nThird\n')
        quit_editor(ch)

    def test_join_adjacent_generated_lists_and_protect_distinct_styles(self):
        content=CONTENT.split('<office:text>')[0]+'<office:text>'+(
            '<text:p text:style-name="Body">First</text:p><text:p>Second</text:p>'
            '</office:text></office:body></office:document-content>')
        fixture(self.p,content)
        ch=open_editor(self.p)
        ch.send('\x1bl');ch.expect('List type');ch.send('b\r');ch.expect('Structure updated')
        ch.send('\x1b[B\x1bl');ch.expect('List type');ch.send('b\r');ch.expect('Structure updated')
        save(ch)
        self.assertEqual(len(ET.fromstring(xml(self.p)).findall('.//office:text/text:list',NS)),2)
        ch.send('\x1b[A\x1bmj');ch.expect('Structure updated');save(ch)
        root=ET.fromstring(xml(self.p));items=root.findall('.//text:list-item/text:p',NS)
        self.assertEqual(len(root.findall('.//office:text/text:list',NS)),1)
        self.assertEqual([x.text for x in items],['First','Second'])
        self.assertEqual(items[0].get('{%s}style-name'%TXT),'Body')
        quit_editor(ch)
        # Construct independent bullet and number list styles.
        fixture(self.p,content)
        ch=open_editor(self.p)
        ch.send('\x1bl');ch.expect('List type');ch.send('b\r');ch.expect('Structure updated')
        ch.send('\x1b[B\x1bl');ch.expect('List type');ch.send('n\r');ch.expect('Structure updated')
        save(ch)
        ch.send('\x1b[A\x1bmj');ch.expect('Lists have different styles');save(ch)
        self.assertEqual(len(ET.fromstring(xml(self.p)).findall('.//office:text/text:list',NS)),2)
        quit_editor(ch)

    def test_clear_direct_formatting_preserves_named_styles(self):
        auto=('<style:style style:name="AutoP" style:family="paragraph" style:parent-style-name="Body"><style:paragraph-properties fo:text-align="right"/></style:style>'
              '<style:style style:name="AutoC" style:family="text" style:parent-style-name="OldItalic"><style:text-properties fo:font-weight="bold"/></style:style>'
              '<style:style style:name="Direct" style:family="text"><style:text-properties fo:font-weight="bold"/></style:style>')
        paragraph='<text:p text:style-name="AutoP"><text:span text:style-name="AutoC">One</text:span><text:span text:style-name="Direct">Two</text:span></text:p>'
        content=CONTENT.split('<office:text>')[0].replace('<office:automatic-styles/>','<office:automatic-styles>'+auto+'</office:automatic-styles>')+'<office:text>'+paragraph+'</office:text></office:body></office:document-content>'
        fixture(self.p,content)
        config=self.p.parent/'config';config.write_text('bind.clear-format = Alt-H\n')
        ch=open_editor(self.p,config)
        ch.send('\x1bh');ch.expect('Direct formatting cleared')
        save(ch)
        root=ET.fromstring(xml(self.p));p=root.find('.//office:text/text:p',NS)
        self.assertEqual(p.get('{'+TXT+'}style-name'),'Body')
        span=p.find('text:span',NS)
        self.assertEqual(span.get('{'+TXT+'}style-name'),'OldItalic')
        self.assertEqual(span.tail,'Two')
        ch.sendcontrol('z');ch.expect('Undo');save(ch)
        self.assertEqual(xml(self.p),content.encode())
        quit_editor(ch)

    def test_pl7_appearance_rc_autosave(self):
        cfg=self.p.parent/'appearance.rc'
        cfg.write_text('theme = black\nborders = ascii\nautosave = 1\n')
        env={**os.environ,'HOME':str(self.p.parent),'ODDTEXT_CONFIG':str(cfg),
             'TERM':'xterm','LC_ALL':'C.UTF-8'}
        env.pop('ODDTEXT_AUTOSAVE_SECONDS',None)
        effective=subprocess.check_output([EXE,'--keybindings'],text=True,env=env)
        self.assertIn('theme = mono\n',effective)
        self.assertIn('autosave = 1\n',effective)
        overridden=subprocess.check_output([EXE,'--keybindings'],text=True,
                env={**env,'ODDTEXT_AUTOSAVE_SECONDS':'0'})
        self.assertIn('autosave = 0\n',overridden)
        fixture(self.p); original=self.p.read_bytes()
        ch=pexpect.spawn(EXE,[str(self.p)],encoding='utf-8',timeout=6,env=env)
        try:
            ch.expect('Opened ODT');ch.send('A')
            root=self.p.parent/'.oddtext-recovery'; deadline=time.time()+6
            while time.time()<deadline and not list(root.glob('session-*/recovery.odt')):time.sleep(.1)
            self.assertEqual(len(list(root.glob('session-*/recovery.odt'))),1)
            self.assertEqual(original,self.p.read_bytes())
            ch.sendcontrol('s'); ch.expect('Saved ')
            ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_autosave_snapshot_survives_kill(self):
        fixture(self.p)
        original=self.p.read_bytes()
        env={**os.environ,'HOME':str(self.p.parent),'ODDTEXT_CONFIG':str(self.p.parent/'no-config'), 'ODDTEXT_AUTOSAVE_SECONDS':'1','TERM':'xterm','LC_ALL':'C.UTF-8'}
        ch=pexpect.spawn(EXE,[str(self.p)],encoding='utf-8',timeout=6,env=env)
        try:
            ch.expect('Opened ODT');ch.send('A')
            root=self.p.parent/'.oddtext-recovery'
            deadline=time.time()+7
            while time.time()<deadline and not list(root.glob('session-*/recovery.odt')):time.sleep(.1)
            copies=list(root.glob('session-*/recovery.odt'));self.assertEqual(len(copies),1)
            ch.send('B')
            deadline=time.time()+7
            while time.time()<deadline:
                if 'ABHello' in dump(copies[0]):break
                time.sleep(.15)
            self.assertIn('ABHello',dump(copies[0]))
            os.kill(ch.pid,signal.SIGKILL);ch.expect(pexpect.EOF)
            self.assertEqual(self.p.read_bytes(),original)
            with zipfile.ZipFile(copies[0]) as z:
                self.assertEqual(z.read('unknown.bin'),EXTRAS['unknown.bin'])
                self.assertIsNone(z.testzip())
            self.assertIn(str(copies[0]),subprocess.check_output([EXE,'--recoveries'],text=True,env=env))
        finally:ch.close(force=True)

    def test_recovery_cleared_on_save_and_discard(self):
        env={**os.environ,'HOME':str(self.p.parent),'ODDTEXT_CONFIG':str(self.p.parent/'config'),'ODDTEXT_AUTOSAVE_SECONDS':'0','TERM':'xterm','LC_ALL':'C.UTF-8'}
        (self.p.parent/'config').write_text('bind.recovery = Alt-H\n')
        ch=pexpect.spawn(EXE,[str(self.p)],encoding='utf-8',timeout=6,env=env)
        try:
            ch.expect('New ODT');ch.send('Draft');ch.send('\x1bh');ch.expect('Recovery copy saved')
            root=self.p.parent/'.oddtext-recovery'
            self.assertEqual(len(list(root.glob('session-*/recovery.odt'))),1)
            save(ch);self.assertFalse(list(root.glob('session-*/recovery.odt')))
            ch.send('More');ch.send('\x1bh');ch.expect('Recovery copy saved')
            ch.send('\x1bq');ch.expect('Save changes');ch.send('o');ch.expect(pexpect.EOF)
            self.assertFalse(list(root.glob('session-*/recovery.odt')))
            self.assertEqual(dump(self.p),'Draft\n')
        finally:ch.close(force=True)

    def test_canonicalize_equivalent_spans_undo_and_idempotence(self):
        styles = ''.join(f'<style:style style:name="{name}" style:family="text"><style:text-properties fo:font-style="italic" fo:color="{color}"/></style:style>'
                         for name, color in [('T1','#111111'),('T2','#111111'),('T3','#222222')])
        paragraph = ('<text:p><text:span text:style-name="T1">del</text:span>'
                     '<text:span text:style-name="T2">ivering</text:span>'
                     '<text:span text:style-name="T1"> tea</text:span>'
                     '<text:span text:style-name="T3">!</text:span></text:p>'
                     '<text:p><text:span text:style-name="T3">a</text:span><!-- preserve this --><text:span text:style-name="T3">?</text:span></text:p>')
        content = CONTENT.replace('<office:automatic-styles/>','<office:automatic-styles>'+styles+'</office:automatic-styles>').replace(UNT,paragraph)
        fixture(self.p,content)
        before=dump(self.p)
        ch=open_editor(self.p)
        ch.sendcontrol('a')
        ch.send('\x1bz')
        ch.expect('Canonicalize: merged 2 redundant spans')
        ch.send('\x1bz')
        ch.expect('Canonicalize: no safely mergeable spans')
        ch.sendcontrol('z')
        ch.expect('Undo')
        save(ch)
        self.assertIn(paragraph.encode(),xml(self.p))
        ch.sendcontrol('y')
        ch.expect('Redo')
        save(ch)
        quit_editor(ch)
        result=xml(self.p)
        self.assertIn(b'<text:span text:style-name="T1">delivering tea</text:span>',result)
        self.assertIn(b'<!-- preserve this -->',result)
        self.assertIn(styles.encode(),result)
        self.assertIn(OBJECT.encode(),result)
        self.assertEqual(dump(self.p),before)

    def test_canonicalize_current_paragraph_and_navigation(self):
        frag='<text:p><text:span text:style-name="OldItalic">one</text:span><text:span text:style-name="OldItalic">two</text:span></text:p>'
        fixture(self.p,CONTENT.replace(UNT,frag+frag))
        ch=open_editor(self.p)
        ch.send('\x1b[1;5B')
        ch.send('\x1bz')
        ch.expect('Canonicalize: merged 1 redundant spans')
        save(ch)
        quit_editor(ch)
        result=xml(self.p)
        self.assertEqual(result.count(frag.encode()),1)
        self.assertIn(b'<text:span text:style-name="OldItalic">onetwo</text:span>',result)

    def test_chooser_large_sparse_file(self):
        fixture(self.p)
        huge=self.p.parent/'large.odt'
        with huge.open('wb') as f:
            f.truncate(5*1024**3)
        ch=open_editor(self.p)
        ch.sendcontrol('o')
        ch.expect('Open ODT / text:')
        ch.expect('large.odt')
        ch.expect('5242880 KB')
        ch.send('\x1b')
        ch.expect(r"Oddtext [0-9]+\.[0-9]+\.[0-9]+")
        quit_editor(ch)

    def test_phase1_replace_all_undo_and_protected_runs(self):
        content = CONTENT.replace('Hello ', 'café Hello ').replace(
            UNT, '<text:p>café café</text:p><text:p>ca<text:span text:style-name="OldItalic">fé</text:span></text:p>')
        content = content.replace('Before ', 'café Before ')
        fixture(self.p, content)
        ch = open_editor(self.p)
        ch.sendcontrol('g')
        ch.expect('Find and replace')
        ch.expect('Replace text')
        ch.send('café\t茶 café\t\x1b[C\r')
        ch.expect('Replaced 4; skipped 2')
        ch.sendcontrol('z')
        ch.expect('Undo')
        save(ch)
        self.assertEqual(xml(self.p), content.encode())
        ch.sendcontrol('y')
        ch.expect('Redo')
        save(ch)
        quit_editor(ch)
        result = xml(self.p)
        self.assertEqual(dump(self.p).count('茶 café'), 4)
        self.assertIn(b'<text:p>ca<text:span', result)
        self.assertIn('café Before '.encode(), result)
        self.assertIn(TABLE.encode(), result)

    def test_phase1_replace_next_and_empty_replacement(self):
        ch = open_editor(self.p)
        ch.send('one one one')
        ch.send('\x1b[1;5H')
        ch.sendcontrol('g')
        ch.expect('Find and replace')
        ch.expect('Replace text')
        ch.send('one\r')
        ch.expect('Replaced 1; skipped 0')
        save(ch)
        quit_editor(ch)
        self.assertEqual(dump(self.p).rstrip('\n'), ' one one')

    def test_phase1_statistics_select_all_and_undo(self):
        ch = open_editor(self.p)
        ch.send('one two\rthree')
        ch.send('\x1bv')
        ch.expect('ocument statistics')
        ch.send('d')
        ch.expect('Document statistics')
        ch.expect(r'Words:\s+3')
        ch.expect(r'Characters:\s+12')
        ch.expect(r'Paragraphs:\s+2')
        ch.expect(r'\[ OK \]')
        ch.send('X')  # modal consumes editing keys
        ch.setwinsize(28, 90)
        ch.expect('Document statistics')
        ch.expect(r'\[ OK \]')
        ch.send('\r')
        ch.sendcontrol('a')
        ch.expect('Document selected')
        ch.send('\x1bv')
        ch.expect('ocument statistics')
        ch.send('d')
        ch.expect('Selection statistics')
        ch.expect(r'Words:\s+3')
        ch.expect(r'Characters:\s+12')
        ch.expect(r'Paragraphs:\s+2')
        ch.expect(r'\[ OK \]')
        ch.send('\x1b')
        ch.expect('MARK')
        ch.send('X')
        ch.sendcontrol('z')
        ch.expect('Undo')
        save(ch)
        quit_editor(ch)
        self.assertEqual(dump(self.p), 'one two\nthree\n')

    def test_statistics_modal_mouse_and_narrow_terminal(self):
        fixture(self.p)
        ch = open_editor(self.p)
        ch.send('\x1bvd')
        ch.expect('Document statistics')
        ch.expect(r'\[ OK \]')
        ch.setwinsize(8, 24)
        ch.expect('Document stats')
        ch.expect(r'\[ OK \]')
        # Centred dialog: x=2, y=2, OK starts at column 10, row 6.
        ch.send('\x1b[<0;11;6M')
        ch.expect(r"Oddtext [0-9]+\.[0-9]+\.[0-9]+")
        quit_editor(ch)
        self.assertEqual(xml(self.p), CONTENT.encode())

    def test_new_odt_unicode_styles_and_paragraphs(self):
        ch = open_editor(self.p)
        ch.send("Héllo ")
        ch.sendcontrol("b")
        ch.send("bold")
        ch.sendcontrol("b")
        ch.send("!")
        ch.send("\rSecond")
        ch.sendcontrol("j")
        ch.send("line")
        ch.send("\t")  # literal tab
        ch.send("tab")
        save(ch)
        quit_editor(ch)
        with zipfile.ZipFile(self.p) as z:
            self.assertEqual(z.namelist()[0], "mimetype")
            self.assertEqual(z.getinfo("mimetype").compress_type, zipfile.ZIP_STORED)
            self.assertEqual(z.read("mimetype"), MIME)
            self.assertIsNone(z.testzip())
            for name in ("content.xml", "styles.xml", "meta.xml", "settings.xml", "META-INF/manifest.xml"):
                ET.fromstring(z.read(name))
        root = ET.fromstring(xml(self.p))
        self.assertEqual(len(root.findall(".//text:p", NS)), 2)
        self.assertIn("Héllo bold!", dump(self.p))
        self.assertIn("Second\nline\ttab", dump(self.p))
        self.assertIn(b'fo:font-weight="bold"', xml(self.p))

    def test_preserve_and_update_twice(self):
        fixture(self.p)
        ch = open_editor(self.p)
        ch.send("Edited ")
        ch.sendcontrol("u")
        ch.send("underline ")
        save(ch)
        ch.send("again ")
        save(ch)
        quit_editor(ch)
        payload = xml(self.p)
        ET.fromstring(payload)
        for fragment in (TABLE, OBJECT, LIST, UNT):
            self.assertIn(fragment.encode(), payload)
        self.assertIn(b'OldItalic', payload)
        self.assertIn("Edited underline again Hello world  café & tea.", dump(self.p))
        with zipfile.ZipFile(self.p) as z:
            self.assertEqual(z.namelist()[0], "mimetype")
            self.assertEqual(z.getinfo("mimetype").compress_type, zipfile.ZIP_STORED)
            for name, data in EXTRAS.items():
                self.assertEqual(z.read(name), data)
        ch = open_editor(self.p)
        save(ch)
        quit_editor(ch)
        self.assertEqual(xml(self.p), payload)

    def test_undo_redo_selection_and_style(self):
        ch = open_editor(self.p)
        ch.send("Alpha")
        ch.sendcontrol("z")
        ch.expect("Undo")
        ch.sendcontrol("y")
        ch.expect("Redo")
        ch.send("\x1b[H")
        ch.send("\x1b[14~") # F4 mark
        ch.send("\x1b[F")
        ch.send("\x1bi")
        ch.expect("Selection formatted")
        ch.send("\x1b")
        ch.send("\x1b[20~") # F9
        ch.expect("Paragraph styles")
        ch.send("\x1b[B\r")
        ch.expect("Paragraph style applied")
        save(ch)
        quit_editor(ch)
        root = ET.fromstring(xml(self.p))
        h = root.find(".//text:h", NS)
        self.assertIsNotNone(h)
        self.assertEqual(h.attrib[f"{{{TXT}}}outline-level"], "1")
        self.assertIn("Alpha", dump(self.p))
        self.assertIn(b'fo:font-style="italic"', xml(self.p))

    def test_join_reopen_and_save_as(self):
        ch = open_editor(self.p)
        ch.send("One\rTwo")
        save(ch)
        quit_editor(ch)
        ch = open_editor(self.p)
        ch.send("\x1b[F\x1b[3~")  # end of first paragraph + delete joins
        ch.send(" ")
        other = self.p.with_name("copy.odt")
        ch.send("\x1b[19~") # F8
        ch.expect("Save as:")
        ch.sendcontrol("u")
        ch.send(str(other)+"\r")
        ch.expect("Saved ")
        quit_editor(ch)
        self.assertEqual(dump(other).strip(), "One Two")
        self.assertEqual(dump(self.p).strip(), "One\nTwo")

    def test_readonly_and_external_change(self):
        fixture(self.p)
        ch = open_editor(self.p)
        # The inline image itself remains protected.
        ch.send("\x1b[B"*3)
        ch.send("\x1b[H"+"\x1b[C"*8+"X")
        ch.expect("Protected inline object")
        ch.sendcontrol("s")
        ch.expect("Saved ")
        old = xml(self.p)
        # Change archive from outside editor. Subsequent save must refuse.
        fixture(self.p, CONTENT.replace("Hello", "Externally edited"))
        ch.sendcontrol("s")
        ch.expect("Original changed on disk")
        quit_editor(ch)
        self.assertIn(b"Externally edited", xml(self.p))
        self.assertEqual(old, CONTENT.encode())

    def test_metadata_and_clipboard(self):
        decl = '<text:sequence-decls><text:sequence-decl text:name="Figure" text:display-outline-level="0"/></text:sequence-decls>'
        content = CONTENT.replace("<office:text>", "<office:text>"+decl)
        fixture(self.p, content)
        ch = open_editor(self.p)
        ch.send("\x1b[14~") # mark
        ch.send("\x1b[C"*5)
        ch.sendcontrol("c")
        ch.expect("5 characters copied")
        ch.send("\x1b[H")
        ch.sendcontrol("v")
        ch.expect("Pasted 5 characters")
        save(ch)
        quit_editor(ch)
        self.assertIn("HelloHello world", dump(self.p))
        self.assertIn(decl.encode(), xml(self.p))

    def test_tracked_changes_readonly(self):
        content = CONTENT.replace("<office:text>", "<office:text><text:tracked-changes/>")
        fixture(self.p, content)
        ch = open_editor(self.p)
        ch.send("X")
        ch.expect("Read-only block")
        save(ch)
        quit_editor(ch)
        self.assertEqual(xml(self.p), content.encode())

    def test_property_inspector_reveal_and_font_face(self):
        ch = open_editor(self.p)
        ch.send("Heading")
        ch.send("\x1b[20~")
        ch.expect("Paragraph styles")
        ch.send("\x1b[B\r")
        ch.expect("Paragraph style applied")
        ch.send("\x1bp")
        ch.expect("Formatting inspector")
        ch.send("\r")
        ch.expect("Font family")
        ch.send("c")
        ch.send("Arial\r")
        ch.expect("Applied locally")
        ch.send("\x1b[B\r")
        ch.expect("Font size")
        ch.send("c")
        ch.sendcontrol("u")
        ch.send("24pt\r")
        ch.expect("Applied locally")
        ch.send("\x1b")
        ch.expect("Property applied locally")
        ch.sendcontrol("r")
        ch.expect("Arial 24pt")
        save(ch)
        quit_editor(ch)
        q = ET.fromstring(xml(self.p))
        h = q.find(".//text:h", NS)
        name = h.attrib[f"{{{TXT}}}style-name"]
        st = next(s for s in q.findall(".//style:style", NS) if s.attrib[f"{{{STY}}}name"] == name)
        self.assertEqual(st.attrib[f"{{{STY}}}parent-style-name"], "Heading_20_1")
        props = st.find("style:text-properties", NS)
        self.assertEqual(props.attrib[f"{{{FO}}}font-size"], "24pt")
        font = props.attrib[f"{{{STY}}}font-name"]
        face = next(f for f in q.findall(".//style:font-face", NS) if f.attrib[f"{{{STY}}}name"] == font)
        self.assertIn("Arial", str(face.attrib))
        p = subprocess.run([EXE, "--check", str(self.p)], capture_output=True, text=True)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        # Reopen and confirm resolved formatting.
        ch = open_editor(self.p)
        ch.sendcontrol("r")
        ch.expect("Arial 24pt")
        quit_editor(ch)

    def test_clone_automatic_style_preserves_unknown_children(self):
        automatic = '<office:automatic-styles><style:style style:name="P1" style:family="paragraph" style:parent-style-name="Body"><style:paragraph-properties fo:margin-left="1cm"><style:tab-stops><style:tab-stop style:position="2cm"/></style:tab-stops></style:paragraph-properties><style:text-properties fo:font-size="150%" fo:color="#123456"/></style:style></office:automatic-styles>'
        content = CONTENT.replace("<office:automatic-styles/>", automatic).replace('text:style-name="Body">Hello', 'text:style-name="P1">Hello')
        styles = STYLES.replace('<style:paragraph-properties fo:text-align="center"/>','<style:paragraph-properties fo:text-align="center"/><style:text-properties fo:font-size="12pt"/>')
        fixture(self.p,content,{"styles.xml":styles.encode()})
        ch = open_editor(self.p)
        ch.sendcontrol("r")
        ch.expect("18pt")
        ch.send("\x1bp")
        ch.expect("Formatting inspector")
        ch.send("\x1b[B\r")
        ch.expect("Font size")
        ch.send("c")
        ch.sendcontrol("u")
        ch.send("24pt\r")
        ch.expect("Applied locally")
        ch.send("\x1b")
        ch.expect("Property applied locally")
        save(ch)
        quit_editor(ch)
        x=ET.fromstring(xml(self.p))
        para=x.find(".//text:p",NS)
        name=para.attrib[f"{{{TXT}}}style-name"]
        st=next(s for s in x.findall(".//style:style",NS) if s.attrib[f"{{{STY}}}name"]==name)
        self.assertIsNotNone(st.find(".//style:tab-stop",NS))
        self.assertEqual(st.find("style:text-properties",NS).attrib[f"{{{FO}}}color"],"#123456")
        self.assertEqual(st.find("style:text-properties",NS).attrib[f"{{{FO}}}font-size"],"24pt")
        self.assertIn(automatic.encode().split(b"</office:automatic-styles>")[0],xml(self.p))
        self.assertIn(TABLE.encode(),xml(self.p))

    def test_inspector_character_and_undo(self):
        ch=open_editor(self.p)
        ch.send("abc")
        ch.send("\x1bp")
        ch.expect("Formatting inspector")
        ch.send("\t")
        ch.expect("Character scope")
        ch.send("\x1b[B\r")
        ch.expect("Font size")
        ch.send("c")
        ch.sendcontrol("u")
        ch.send("20pt\r")
        ch.expect("Applied locally")
        ch.send("\x1b")
        ch.expect("Property applied locally")
        ch.sendcontrol("z")
        ch.expect("Undo")
        save(ch)
        quit_editor(ch)
        self.assertNotIn(b'20pt',xml(self.p))
        self.assertEqual(dump(self.p).strip(),"abc")

    def test_cli_tree_check_recover(self):
        bad=CONTENT.replace('text:style-name="Body">Hello','text:style-name="MissingStyle">Hello').replace('Pictures/p.png','Pictures/missing.png')
        fixture(self.p,bad)
        before=self.p.read_bytes()
        p=subprocess.run([EXE,"--check",str(self.p)],capture_output=True,text=True)
        self.assertNotEqual(p.returncode,0)
        self.assertIn("MissingStyle",p.stdout)
        self.assertIn("Pictures/missing.png",p.stdout)
        tree=subprocess.check_output([EXE,"--tree",str(self.p)],text=True)
        self.assertIn("table:table",tree)
        self.assertIn("style:text-properties",tree)
        self.assertEqual(self.p.read_bytes(),before)
        broken=CONTENT.split(UNT)[0] + '<text:p>Recover this text'
        fixture(self.p,broken)
        p=subprocess.run([EXE,"--recover-text",str(self.p)],capture_output=True,text=True)
        self.assertNotEqual(p.returncode,0)
        self.assertIn("Hello world",p.stdout)
        self.assertIn("Recover this text",p.stdout)
        self.assertIn("Partial recovery",p.stderr)

    def test_interactive_tree(self):
        fixture(self.p)
        ch=open_editor(self.p)
        ch.send("\x1bt")
        ch.expect("ODT structure")
        ch.expect("table:table")
        ch.send("i")
        ch.expect("XML node attributes")
        ch.send("\x1b")
        ch.expect("ODT structure")
        ch.send("\x1b")
        ch.expect(r"Oddtext [0-9]+\.[0-9]+\.[0-9]+")
        quit_editor(ch)

    def test_default_style_alignment_and_undo(self):
        content=CONTENT.split("<office:text>")[0]+"<office:text>"+(
            '<text:p>First paragraph</text:p><text:p text:style-name="Body">Explicit centre</text:p>'
            '</office:text></office:body></office:document-content>')
        styles=STYLES.replace('<office:styles>', '<office:styles><style:default-style style:family="paragraph"><style:paragraph-properties fo:margin-bottom="0.14in"/><style:text-properties fo:font-size="12pt"/></style:default-style>')
        fixture(self.p,content,{"styles.xml":styles.encode()})
        ch=open_editor(self.p)
        ch.send("\x1bp"+"\x1b[B"*7)
        ch.expect("Formatting inspector")
        ch.send("d")
        ch.expect("Shared default style:")
        ch.send("\r")
        ch.expect("Paragraph alignment")
        ch.send("j")
        ch.expect("Change shared style everywhere")
        ch.send("\x1b[C\r")
        ch.expect("Default paragraph style updated")
        ch.send("\x1b")
        ch.expect("Default paragraph style changed")
        save(ch)
        with zipfile.ZipFile(self.p) as z:
            edited=z.read("styles.xml")
            self.assertEqual(z.read("content.xml"),content.encode())
            root=ET.fromstring(edited)
            default=root.find(".//style:default-style/style:paragraph-properties",NS)
            self.assertEqual(default.get("{%s}text-align"%FO),"justify")
            self.assertEqual(default.get("{%s}margin-bottom"%FO),"0.14in")
            self.assertEqual(root.find(".//style:style/style:paragraph-properties",NS).get("{%s}text-align"%FO),"center")
        ch.sendcontrol("z")
        ch.expect("Undo")
        save(ch)
        with zipfile.ZipFile(self.p) as z:
            self.assertEqual(z.read("styles.xml"),styles.encode())
        ch.sendcontrol("y")
        ch.expect("Redo")
        save(ch)
        with zipfile.ZipFile(self.p) as z:
            self.assertEqual(z.read("styles.xml"),edited)
        quit_editor(ch)

    def test_create_default_style_from_manager(self):
        fixture(self.p)
        ch=open_editor(self.p)
        ch.send("\x1b=")
        ch.expect("Named paragraph styles")
        ch.send("e")
        ch.expect("Shared default style:")
        ch.send("\x1b[B"*7+"\r")
        ch.expect("Paragraph alignment")
        ch.send("j")
        ch.expect("Change shared style everywhere")
        ch.send("\x1b[C\r")
        ch.expect("Default paragraph style updated")
        ch.send("\x1b")
        ch.expect("Named paragraph styles")
        ch.send("\x1b")
        ch.expect_exact(TITLE)
        save(ch)
        with zipfile.ZipFile(self.p) as z:
            root=ET.fromstring(z.read("styles.xml"))
            self.assertEqual(root.find(".//style:default-style/style:paragraph-properties",NS).get("{%s}text-align"%FO),"justify")
            self.assertEqual(z.read("content.xml"),CONTENT.encode())
        quit_editor(ch)

    def test_default_style_menu_and_inherited_scope(self):
        ch=open_editor(self.p)
        ch.send("Test text")
        ch.send("\x1bmd")
        ch.expect("Shared default style:")
        ch.send("\r")
        ch.expect("Paragraph alignment")
        ch.send("c")
        ch.expect("Change shared style everywhere")
        ch.send("\x1b[C\r")
        ch.expect("Default paragraph style updated")
        ch.send("\x1b")
        ch.expect("Default paragraph style changed")
        ch.send("\x1bp"+"\x1b[B"*7+"n")
        ch.expect("Shared default style:")
        ch.send("\r")
        ch.expect("Paragraph alignment")
        ch.send("j")
        ch.expect("Change shared style everywhere")
        ch.send("\x1b[C\r")
        ch.expect("Default paragraph style updated")
        ch.send("\x1b")
        ch.expect("Default paragraph style changed")
        save(ch)
        with zipfile.ZipFile(self.p) as z:
            root=ET.fromstring(z.read("styles.xml"))
            self.assertEqual(root.find(".//style:default-style/style:paragraph-properties",NS).get("{%s}text-align"%FO),"justify")
            para=ET.fromstring(z.read("content.xml")).find(".//text:p",NS)
            self.assertIsNone(para.get("{%s}style-name"%TXT))
        quit_editor(ch)

    def test_tree_edit_default_style(self):
        ch=open_editor(self.p)
        ch.send("Test text")
        ch.send("\x1bt")
        ch.expect("ODT structure")
        # content root, automatic styles, body, text, paragraph, styles.xml.
        ch.send("\x1b[B"*6+"\x1b[C\x1b[B\x1b[C\x1b[B\x1b[C\x1b[B")
        ch.expect("style:default-style")
        ch.send("e")
        ch.expect("Shared default style:")
        ch.send("\x1b[B"*7+"\r")
        ch.expect("Paragraph alignment")
        ch.send("j")
        ch.expect("Change shared style everywhere")
        ch.send("\x1b[C\r")
        ch.expect("Default paragraph style updated")
        ch.send("\x1b")
        ch.expect("Default paragraph style changed")
        save(ch)
        with zipfile.ZipFile(self.p) as z:
            root=ET.fromstring(z.read("styles.xml"))
            self.assertEqual(root.find(".//style:default-style/style:paragraph-properties",NS).get("{%s}text-align"%FO),"justify")
        quit_editor(ch)

    def test_shared_named_style_and_undo_after_save(self):
        ch=open_editor(self.p)
        for text in ("First title","Second title"):
            ch.send(text)
            ch.send("\x1b[20~")
            ch.expect("Paragraph styles")
            ch.send("\x1b[B\r")
            ch.expect("Paragraph style applied")
            if text=="First title":
                ch.send("\r")
        ch.send("\x1bp")
        ch.expect("Formatting inspector")
        ch.send("n")
        ch.expect("Shared named style")
        ch.send("\r")
        ch.expect("Font family")
        ch.send("c")
        ch.send("Arial\r")
        ch.expect("Change shared style everywhere")
        ch.send("\x1b[C\r")
        ch.expect("Shared named style updated")
        ch.send("\x1b[B\r")
        ch.expect("Font size")
        ch.send("c")
        ch.sendcontrol("u")
        ch.send("24pt\r")
        ch.expect("Change shared style everywhere")
        ch.send("\x1b[C\r")
        ch.expect("Shared named style updated")
        ch.send("\x1b")
        ch.expect("Shared named style changed")
        ch.sendcontrol("r")
        ch.expect("Arial 24pt")
        ch.expect("Arial 24pt")
        save(ch)
        with zipfile.ZipFile(self.p) as z:
            saved=z.read("styles.xml")
            content=z.read("content.xml")
        ET.fromstring(saved)
        self.assertIn(b'24pt',saved)
        self.assertIn(b'Arial',saved)
        self.assertNotIn(b'Arial',content)
        ch.sendcontrol("z")
        ch.expect("Undo")
        save(ch)
        with zipfile.ZipFile(self.p) as z:
            self.assertNotIn(b'24pt',z.read("styles.xml"))
            self.assertEqual(z.read("content.xml"),content)
        ch.sendcontrol("y")
        ch.expect("Redo")
        save(ch)
        quit_editor(ch)
        with zipfile.ZipFile(self.p) as z:
            self.assertEqual(z.read("styles.xml"),saved)
        self.assertEqual(subprocess.run([EXE,"--check",str(self.p)],capture_output=True).returncode,0)

    def test_multiple_paragraph_clipboard_and_deletion(self):
        ch=open_editor(self.p)
        ch.send("Title")
        ch.send("\x1b[20~")
        ch.expect("Paragraph styles")
        ch.send("\x1b[B\r")
        ch.expect("Paragraph style applied")
        ch.send("\rBody")
        ch.sendcontrol("b")
        ch.send(" bold")
        ch.sendcontrol("b")
        ch.send("\x1b[1;5H") # ctrl-home
        ch.send("\x1b[14~") # mark
        ch.send("\x1b[1;5F") # ctrl-end
        ch.sendcontrol("x")
        ch.expect("2 paragraphs cut")
        ch.sendcontrol("v")
        ch.expect("2 paragraphs")
        save(ch)
        quit_editor(ch)
        q=ET.fromstring(xml(self.p))
        self.assertIsNotNone(q.find(".//text:h",NS))
        self.assertIn("Title\nBody bold",dump(self.p))
        self.assertIn(b'fo:font-weight="bold"',xml(self.p))

    def test_cross_paragraph_protected_object(self):
        fixture(self.p)
        ch=open_editor(self.p)
        ch.send("\x1b[14~")
        ch.send("\x1b[1;5F")
        ch.sendcontrol("x")
        ch.expect("protected XML structure")
        save(ch)
        quit_editor(ch)
        self.assertEqual(xml(self.p),CONTENT.encode())

    def test_legacy_list_positions_on_save(self):
        legacy = ('<text:list-style style:name="Oddtext_List_9">'
                  '<text:list-level-style-bullet text:level="1" text:bullet-char="&#x2022;"/>'
                  '<text:list-level-style-bullet text:level="2" text:bullet-char="&#x2022;"/>'
                  '<text:list-level-style-bullet text:level="3" text:bullet-char="&#x2022;">'
                  '<style:list-level-properties text:space-before="1in"/>'
                  '</text:list-level-style-bullet></text:list-style>')
        other = ('<text:list-style style:name="Imported">'
                 '<text:list-level-style-bullet text:level="1" text:bullet-char="*"/>'
                 '</text:list-style>')
        content = CONTENT.replace('<office:automatic-styles/>',
                                  '<office:automatic-styles>'+legacy+other+'</office:automatic-styles>')
        fixture(self.p, content)
        ch = open_editor(self.p)
        save(ch)
        result = xml(self.p)
        root = ET.fromstring(result)
        levels = root.findall(".//style:list-level-label-alignment", NS)
        self.assertEqual([a.get(f"{{{FO}}}margin-left") for a in levels], ["24pt", "48pt"])
        self.assertIn(other.encode(), result)
        self.assertIn(b'text:space-before="1in"', result)
        self.assertEqual(ET.tostring(root.find("office:body", NS)),
                         ET.tostring(ET.fromstring(content).find("office:body", NS)))
        save(ch)
        self.assertEqual(xml(self.p), result)
        quit_editor(ch)

    def test_native_list_and_undo(self):
        ch = open_editor(self.p)
        ch.send("First")
        ch.send("\rSecond")
        ch.send("\x1b[1;5H")
        ch.send("\x1b[14~") # mark
        ch.send("\x1b[1;5F")
        ch.send("\x1bl")
        ch.expect("List type")
        ch.sendcontrol("u")
        ch.send("n\r")
        ch.expect("Structure updated")
        save(ch)
        root = ET.fromstring(xml(self.p))
        self.assertEqual(len(root.findall(".//text:list-item", NS)), 2)
        self.assertEqual(len(root.findall(".//text:list-level-style-number", NS)), 10)
        for level, item in enumerate(root.findall(".//text:list-level-style-number", NS), 1):
            align = item.find("style:list-level-properties/style:list-level-label-alignment", NS)
            self.assertEqual(align.get(f"{{{FO}}}margin-left"), f"{24*level}pt")
            self.assertEqual(align.get(f"{{{FO}}}text-indent"), "-5pt")

        ch.send("\x1b[F")
        ch.send("\rInserted")
        save(ch)
        self.assertEqual(len(ET.fromstring(xml(self.p)).findall(".//text:list-item", NS)), 3)
        ch.sendcontrol("z")
        ch.expect("Undo")
        save(ch)
        ch.sendcontrol("z")
        ch.expect("Undo")
        save(ch)
        self.assertEqual(len(ET.fromstring(xml(self.p)).findall(".//text:list-item", NS)), 2)
        ch.sendcontrol("z")
        ch.expect("Undo")
        save(ch)
        self.assertEqual(len(ET.fromstring(xml(self.p)).findall(".//text:list-item", NS)), 0)
        ch.sendcontrol("y")
        ch.expect("Redo")
        save(ch)
        self.assertEqual(len(ET.fromstring(xml(self.p)).findall(".//text:list-item", NS)), 2)
        quit_editor(ch)

    def test_empty_list_item_delete_undo_and_last_item(self):
        content = CONTENT.split("<office:text>")[0] + "<office:text>" + (
            '<text:list><text:list-item><text:p>First</text:p></text:list-item>'
            '<text:list-item><text:p/></text:list-item>'
            '<text:list-item><text:p>Last</text:p></text:list-item></text:list>'
            '</office:text></office:body></office:document-content>')
        fixture(self.p, content)
        ch = open_editor(self.p)
        ch.send("\x1b[B\x7f")
        ch.expect("Structure updated")
        save(ch)
        self.assertEqual(dump(self.p), "First\nLast\n")
        self.assertEqual(len(ET.fromstring(xml(self.p)).findall(".//text:list-item", NS)), 2)
        ch.sendcontrol("z")
        ch.expect("Undo")
        save(ch)
        self.assertEqual(xml(self.p), content.encode())
        quit_editor(ch)
        single = content.replace('<text:list-item><text:p>First</text:p></text:list-item>', '').replace('<text:list-item><text:p>Last</text:p></text:list-item>', '')
        fixture(self.p, single)
        ch = open_editor(self.p)
        ch.send("\x1b[3~")
        ch.expect("Structure updated")
        save(ch)
        root = ET.fromstring(xml(self.p))
        self.assertIsNone(root.find(".//text:list", NS))
        self.assertIsNotNone(root.find(".//text:p", NS))
        quit_editor(ch)

    def test_compact_list_spacing_and_hidden_metadata(self):
        content = CONTENT.split("<office:text>")[0] + "<office:text>" + (
            '<text:sequence-decls><text:sequence-decl text:name="Figure"/></text:sequence-decls>'
            '<text:p>Before list</text:p><text:p/>'
            '<text:list><text:list-item><text:p>First item</text:p></text:list-item>'
            '<text:list-item><text:p>Second item</text:p></text:list-item></text:list>'
            '</office:text></office:body></office:document-content>')
        fixture(self.p, content)
        ch = open_editor(self.p)
        output = ch.before
        # Each painted document row starts at column 1; metadata must not
        # use a row and the explicit empty paragraph must use only one.
        import re
        rows = {}
        for m in re.finditer(r"\x1b\[(\d+);1H([^\n]*?)(?=\x1b\[\d+;1H|$)", output):
            rows[int(m.group(1))] = m.group(2)
        self.assertIn("Before list", rows[3])
        self.assertIn("First item", rows[5])
        self.assertIn("Second item", rows[6])
        quit_editor(ch)
        self.assertEqual(xml(self.p), content.encode())

    def test_literal_bullet_line_breaks(self):
        content = CONTENT.split("<office:text>")[0] + "<office:text>" + (
            '<text:p>• First item\n• Second item\r\n  • Third item</text:p>'
            '<text:p>Ordinary\n   wrapped XML text.</text:p>'
            '<text:p>Proper<text:line-break/>break</text:p>'
            '</office:text></office:body></office:document-content>')
        fixture(self.p, content)
        expected = '• First item\n• Second item\n• Third item\nOrdinary wrapped XML text.\nProper\nbreak\n'
        self.assertEqual(dump(self.p), expected)
        ch = open_editor(self.p)
        import re
        rows = {int(m.group(1)): m.group(2) for m in re.finditer(
            r"\x1b\[(\d+);1H([^\n]*?)(?=\x1b\[\d+;1H|$)", ch.before)}
        self.assertIn('• First item', rows[3])
        self.assertIn('• Second item', rows[4])
        self.assertIn('• Third item', rows[5])
        save(ch)
        self.assertEqual(xml(self.p), content.encode())
        # Edit on the second visual line, then verify that the two recovered
        # breaks are serialised using the standard ODF representation.
        ch.send("\x1b[B\x1b[F!")
        save(ch)
        quit_editor(ch)
        root = ET.fromstring(xml(self.p))
        para = root.find('.//text:p', NS)
        self.assertEqual(len(para.findall('text:line-break', NS)), 2)
        self.assertEqual(dump(self.p), expected.replace('Second item', 'Second item!'))
        self.assertIn(b'<text:p>Ordinary\n   wrapped XML text.</text:p>', xml(self.p))

    def test_odfpy_multiline_paragraphs(self):
        meta_ns = "urn:oasis:names:tc:opendocument:xmlns:meta:1.0"
        meta = (f'<o:document-meta xmlns:o="{OFF}" xmlns:m="{meta_ns}">'
                '<o:meta><m:generator>ODFPY/1.4.1</m:generator></o:meta>'
                '</o:document-meta>').encode()
        content = CONTENT.split("<office:text>")[0] + "<office:text>" + (
            '<text:p>• First item\n• Second item\nContinuation\r\n  • Third item</text:p>'
            '<text:h text:outline-level="2">Education</text:h>'
            '<text:p>First qualification\nSecond qualification\n\nThird qualification</text:p>'
            '<text:p>\n  Edges still fold.\n  </text:p>'
            '<text:p>Literal \\n is not a break.</text:p>'
            '<text:p>Proper<text:line-break/>break</text:p>'
            '</office:text></office:body></office:document-content>')
        fixture(self.p, content, {"meta.xml": meta})
        expected = ('• First item\n• Second item\nContinuation\n• Third item\n'
                    'Education\nFirst qualification\nSecond qualification\n\nThird qualification\n'
                    'Edges still fold.\nLiteral \\n is not a break.\nProper\nbreak\n')
        self.assertEqual(dump(self.p), expected)
        ch = open_editor(self.p)
        import re
        rows = {int(m.group(1)): m.group(2) for m in re.finditer(
            r"\x1b\[(\d+);1H([^\n]*?)(?=\x1b\[\d+;1H|$)", ch.before)}
        for row, line in enumerate(expected.splitlines()[:4], 3):
            self.assertIn(line, rows[row])
        save(ch)
        self.assertEqual(xml(self.p), content.encode())
        ch.send("\x1b[B\x1b[F!")
        save(ch)
        quit_editor(ch)
        para = ET.fromstring(xml(self.p)).find('.//text:p', NS)
        self.assertEqual(len(para.findall('text:line-break', NS)), 3)
        self.assertEqual(dump(self.p), expected.replace('Second item', 'Second item!'))
        self.assertIn(b'<text:p>First qualification\nSecond qualification', xml(self.p))
        with zipfile.ZipFile(self.p) as z:
            self.assertEqual(z.read('meta.xml'), meta)
        # Without the generator, ordinary raw line feeds remain whitespace.
        fixture(self.p, content)
        self.assertIn('First qualification Second qualification Third qualification', dump(self.p))

    def test_menu_highlight_does_not_restore_document(self):
        ch = open_editor(self.p)
        ch.send("\x1bf")
        ch.expect("Alt-Q")
        try:
            while True:
                ch.read_nonblocking(65536, timeout=0.1)
        except pexpect.TIMEOUT:
            pass
        ch.send("\x1b[B")
        ch.expect("Ctrl-O")
        self.assertNotIn("\x1b[2K", ch.before)
        ch.send("\x1b")
        ch.expect_exact("\x1b[?25h")
        quit_editor(ch)

    def test_short_shift_arrow_sequences(self):
        ch = open_editor(self.p)
        ch.send("ABC\x1b[2D\x1b[;2D")
        ch.sendcontrol("x")
        ch.expect("2 characters cut")
        save(ch)
        quit_editor(ch)
        self.assertEqual(dump(self.p).strip(), "A")

    def test_list_unwrap_and_empty_table_dimensions(self):
        ch=open_editor(self.p)
        ch.send("One")
        ch.send("\x1bl")
        ch.expect("List type")
        ch.send("\r")
        ch.expect("Structure updated")
        ch.send("\x1b[F\rTwo")
        ch.send("\x1bl")
        ch.expect("Unwrap simple list")
        ch.send("y\r")
        ch.expect("Structure updated")
        save(ch)
        self.assertEqual(dump(self.p).strip(),"One\nTwo")
        self.assertEqual(len(ET.fromstring(xml(self.p)).findall(".//text:list",NS)),0)
        ch.send("\x1bg")
        ch.expect("Insert table")
        ch.sendcontrol("u")
        ch.send("2\t\x15"+"2\r")
        ch.expect("Structure updated")
        ch.send("\x1bg")
        ch.expect("Table navigator")
        ch.send("d")
        ch.expect("Structure updated")
        save(ch)
        self.assertEqual(len(ET.fromstring(xml(self.p)).findall(".//table:table-row",NS)),1)
        ch.send("\x1bg")
        ch.expect("Table navigator")
        ch.send("x")
        ch.expect("Structure updated")
        save(ch)
        self.assertEqual(len(ET.fromstring(xml(self.p)).findall(".//table:table-cell",NS)),1)
        quit_editor(ch)

    def test_table_merge_split_vertical_horizontal_and_undo(self):
        ch = open_editor(self.p, dimensions=(35,110))
        ch.send('Before'); ch.send("\x1bg"); ch.expect('Insert table')
        ch.sendcontrol('u'); ch.send('2\t\x15'+'3\r'); ch.expect('Structure updated')
        ch.send('Anchor')
        ch.send("\x1bg"); ch.expect('Table navigator')
        ch.send('m'); ch.expect('Merge from selected cell')
        ch.sendcontrol('u'); ch.send('2\t\x15'+'2\r'); ch.expect('Structure updated')
        save(ch)
        merged = xml(self.p)
        root = ET.fromstring(merged)
        anchor = root.find('.//table:table-cell',NS)
        self.assertEqual(anchor.get(f'{{{TAB}}}number-rows-spanned'),'2')
        self.assertEqual(anchor.get(f'{{{TAB}}}number-columns-spanned'),'2')
        self.assertEqual(len(root.findall('.//table:covered-table-cell',NS)),3)
        self.assertEqual(len(root.findall('.//table:table-cell',NS)),3)
        ps = subprocess.run([EXE,"--postscript",str(self.p)],capture_output=True,check=True)
        self.assertEqual(ps.stderr,b"")
        self.assertEqual(ps.stdout.count(b"rectstroke"),3)
        ch.send("\x1bg"); ch.expect('Table navigator')
        ch.send('\x1b[C\x1b[B'); ch.expect('cell 2,2')
        ch.send('s'); ch.expect('Structure updated')
        save(ch)
        root=ET.fromstring(xml(self.p))
        self.assertEqual(len(root.findall('.//table:table-cell',NS)),6)
        self.assertFalse(root.findall('.//table:covered-table-cell',NS))
        self.assertEqual(root.find('.//table:table-cell/text:p',NS).text,'Anchor')
        ch.sendcontrol('z'); ch.expect('Undo'); save(ch)
        self.assertEqual(xml(self.p),merged)
        ch.sendcontrol('y'); ch.expect('Redo'); save(ch)
        quit_editor(ch)

    def test_table_split_imported_repeated_covered_and_refuse_nonempty_merge(self):
        prefix=CONTENT.split('<office:text>')[0]+'<office:text>'
        suffix='</office:text></office:body></office:document-content>'
        body=('<table:table><table:table-row><table:table-cell table:number-columns-spanned="3">'
              '<text:p>Merged</text:p></table:table-cell><table:covered-table-cell table:number-columns-repeated="2"/>'
              '</table:table-row><table:table-row><table:table-cell><text:p>Keep</text:p></table:table-cell>'
              '<table:table-cell><text:p>Me</text:p></table:table-cell><table:table-cell><text:p/></table:table-cell>'
              '</table:table-row></table:table>')
        fixture(self.p,prefix+body+suffix)
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send("\x1bg"); ch.expect('Table navigator'); ch.send('s'); ch.expect('Structure updated')
        save(ch)
        before=xml(self.p)
        self.assertEqual(len(ET.fromstring(before).findall('.//table:table-cell',NS)),6)
        ch.send("\x1bg"); ch.expect('Table navigator'); ch.send('\x1b[Bm')
        ch.expect('Merge from selected cell'); ch.send('\r')
        ch.expect('Merge requires empty, unmerged cells')
        save(ch)
        self.assertEqual(xml(self.p),before)
        quit_editor(ch)

    def test_table_dialog_cancel_redraw_and_delete(self):
        prefix=CONTENT.split('<office:text>')[0]
        table=TABLE.replace("Keep the table", "Remove this table")
        content=prefix+'<office:text>'+table+'<text:p>Keep this paragraph</text:p></office:text></office:body></office:document-content>'
        fixture(self.p,content)
        ch=open_editor(self.p,dimensions=(35,110))
        try:
            ch.send("\x1ba" + "f"); ch.expect("Table formatting")
            ch.send("\x1b"); ch.expect("Remove this table")
            ch.send("\x1ba" + "f"); ch.expect("Table formatting")
            ch.send("a"); ch.expect("Alignment")
            ch.send("\x1b"); ch.expect("Remove this table")
            ch.send("\x1ba" + "t"); ch.expect("Are you sure")
            ch.send("\r"); ch.expect("Deletion cancelled")
            save(ch)
            self.assertEqual(xml(self.p),content.encode())
            ch.send("\x1ba" + "t"); ch.expect("Are you sure")
            ch.send("\x1b[C\r"); ch.expect("Structure updated")
            save(ch)
            root=ET.fromstring(xml(self.p))
            self.assertIsNone(root.find(".//table:table",NS))
            self.assertIn(b"Keep this paragraph",xml(self.p))
            ch.sendcontrol("z"); ch.expect("Undo"); save(ch)
            self.assertEqual(xml(self.p),content.encode())
            ch.sendcontrol("y"); ch.expect("Redo"); save(ch)
            self.assertIsNone(ET.fromstring(xml(self.p)).find(".//table:table",NS))
            quit_editor(ch)
        finally:
            ch.close(force=True)

    def test_delete_table_between_paragraphs_by_selection(self):
        prefix=CONTENT.split('<office:text>')[0]
        content=prefix+'<office:text><text:p>Before</text:p>'+TABLE+'<text:p>After</text:p></office:text></office:body></office:document-content>'
        fixture(self.p,content)
        ch=open_editor(self.p)
        try:
            # Selection starts at the end of Before and ends at the start of After.
            ch.send("\x1b[F\x1b[14~")
            ch.send("\x1b[1;5B"*2)
            ch.send("\x1b[3~"); ch.expect("Are you sure")
            ch.send("\x1b[C\r"); ch.expect("Structure updated")
            save(ch)
            root=ET.fromstring(xml(self.p))
            self.assertIsNone(root.find(".//table:table",NS))
            self.assertEqual([p.text for p in root.findall(".//text:p",NS)], ["Before","After"])
            quit_editor(ch)
        finally:
            ch.close(force=True)

    def test_confirmed_protected_selection_delete(self):
        fixture(self.p)
        ch=open_editor(self.p)
        try:
            ch.sendcontrol("a")
            ch.send("\x1b[3~"); ch.expect("Are you sure")
            ch.send("\x1b"); ch.expect("Deletion cancelled")
            save(ch)
            self.assertEqual(xml(self.p),CONTENT.encode())
            ch.send("\x1b[3~"); ch.expect("Are you sure")
            ch.send("\x1b[C\r"); ch.expect("Structure updated")
            save(ch)
            root=ET.fromstring(xml(self.p))
            self.assertIsNone(root.find(".//table:table",NS))
            self.assertIsNone(root.find(".//draw:frame",NS))
            self.assertIsNone(root.find(".//text:list",NS))
            ch.sendcontrol("z"); ch.expect("Undo"); save(ch)
            self.assertEqual(xml(self.p),CONTENT.encode())
            quit_editor(ch)
        finally:
            ch.close(force=True)

    def test_table_format_controls_native_styles_and_print(self):
        prefix=CONTENT.split('<office:text>')[0]
        prefix=prefix.replace('<office:automatic-styles/>',
            '<office:automatic-styles><style:style style:name="C" style:family="table-cell">'
            '<style:table-cell-properties fo:border-left="2pt solid #000000" fo:padding-top="9pt" '
            'fo:background-color="#FF0000"/></style:style></office:automatic-styles>')
        body=('<table:table><table:table-row><table:table-cell table:style-name="C"><text:p>One</text:p></table:table-cell>'
              '<table:table-cell table:style-name="C"><text:p>Two</text:p></table:table-cell></table:table-row></table:table>')
        fixture(self.p,prefix+'<office:text>'+body+'</office:text></office:body></office:document-content>')
        ch=open_editor(self.p,dimensions=(35,110))
        def edit(k,prompt,value):
            ch.send("\x1bg"); ch.expect('Table navigator'); ch.send('f'); ch.expect('Table formatting')
            ch.send(k); ch.expect(prompt)
            if k in ('a','v'):
                ch.send('\x1b[H'+' ' * (1 if k=='a' else 2)+'\r')
            else:
                ch.sendcontrol('u'); ch.send(value+'\r')
            ch.expect('Structure updated')
        edit('w','Table width','80%')
        edit('a','Alignment','center')
        edit('w','Table width','4in')
        edit('b','Border','1pt solid #112233')
        edit('p','Cell padding','6pt')
        edit('g','Background','#DDEEFF')
        edit('v','Vertical alignment','bottom')
        edit('h','Minimum row height','48pt')
        save(ch)
        root=ET.fromstring(xml(self.p))
        def props(node,tag):
            name=node.get(f'{{{TAB}}}style-name')
            st=next(x for x in root.findall('.//style:style',NS) if x.get(f'{{{STY}}}name')==name)
            return st.find(tag,NS).attrib
        table=root.find('.//table:table',NS)
        tp=props(table,'style:table-properties')
        self.assertEqual(tp[f'{{{STY}}}width'],'4in')
        self.assertNotIn(f'{{{STY}}}rel-width',tp)
        self.assertEqual(tp[f'{{{TAB}}}align'],'center')
        cells=table.findall('.//table:table-cell',NS)
        cp=props(cells[0],'style:table-cell-properties')
        self.assertEqual(cp[f'{{{FO}}}border'],'1pt solid #112233')
        self.assertEqual(cp[f'{{{FO}}}padding'],'6pt')
        self.assertNotIn(f'{{{FO}}}border-left',cp)
        self.assertNotIn(f'{{{FO}}}padding-top',cp)
        self.assertEqual(cp[f'{{{FO}}}background-color'],'#DDEEFF')
        self.assertEqual(cp[f'{{{STY}}}vertical-align'],'bottom')
        self.assertEqual(cells[1].get(f'{{{TAB}}}style-name'),'C')
        self.assertEqual(props(cells[1],'style:table-cell-properties')[f'{{{FO}}}background-color'],'#FF0000')
        row=table.find('table:table-row',NS)
        self.assertEqual(props(row,'style:table-row-properties')[f'{{{STY}}}min-row-height'],'48pt')
        result=subprocess.run([EXE,'--postscript',str(self.p)],capture_output=True,check=True)
        self.assertEqual(result.stderr,b'')
        self.assertIn(b'162.000 ',result.stdout) # centred 288pt table on Letter
        self.assertIn(b'0.867 0.933 1.000 setrgbcolor',result.stdout)
        ch.sendcontrol('z'); ch.expect('Undo'); save(ch)
        self.assertNotIn(f'{{{TAB}}}style-name',ET.fromstring(xml(self.p)).find('.//table:table-row',NS).attrib)
        quit_editor(ch)

    def test_native_table_edit_undo_and_preservation(self):
        fixture(self.p)
        ch = open_editor(self.p)
        ch.send("\x1bg")
        ch.expect("Insert table")
        ch.sendcontrol("u")
        ch.send("2\t\x15"+"2\r")
        ch.expect("Structure updated")
        ch.send("Cell A")
        ch.send("\x1bg")
        ch.expect("Table navigator")
        ch.send("\x1b[C\r")
        ch.send("Cell B")
        save(ch)
        root=ET.fromstring(xml(self.p))
        tables=root.findall(".//table:table",NS)
        self.assertEqual(len(tables),2)
        self.assertEqual(len(tables[0].findall(".//table:table-cell",NS)),4)
        self.assertEqual([p.text for p in tables[0].findall(".//text:p",NS)][:2],["Cell", "Cell"])
        ch.send("\x1bg")
        ch.expect("Table navigator")
        ch.send("c")
        ch.expect("Structure updated")
        save(ch)
        self.assertEqual(len(ET.fromstring(xml(self.p)).findall(".//table:table",NS)[0].findall(".//table:table-cell",NS)),6)
        ch.sendcontrol("z")
        ch.expect("Undo")
        save(ch)
        self.assertEqual(len(ET.fromstring(xml(self.p)).findall(".//table:table",NS)[0].findall(".//table:table-cell",NS)),4)
        quit_editor(ch)
        self.assertIn(TABLE.encode(),xml(self.p))
        self.assertIn(OBJECT.encode(),xml(self.p))
        self.assertIn(LIST.encode(),xml(self.p))
        with zipfile.ZipFile(self.p) as z:
            for name,data in EXTRAS.items():
                self.assertEqual(z.read(name),data)

    def test_existing_nested_text_edit_and_protected_table(self):
        fixture(self.p)
        ch=open_editor(self.p)
        ch.send("\x1b[B"*2)
        ch.send("\x1b[F")
        ch.send(" edited")
        save(ch)
        quit_editor(ch)
        self.assertIn("Keep the table edited",dump(self.p))
        self.assertIn(OBJECT.encode(),xml(self.p))
        merged=CONTENT.replace('<table:table-cell>', '<table:table-cell table:number-columns-spanned="2">')
        fixture(self.p,merged)
        ch=open_editor(self.p)
        ch.send("\x1b[B"*2)
        ch.send("X")
        ch.expect("Read-only block")
        save(ch)
        quit_editor(ch)
        self.assertEqual(xml(self.p),merged.encode())

    def test_writer_merged_table_and_styled_row(self):
        table = ('<table:table table:name="Imported"><table:table-column table:number-columns-repeated="3"/>'
                 '<table:table-header-rows><table:table-row><table:table-cell table:number-columns-spanned="3" office:value-type="string"><text:p text:style-name="Body">Merged<text:soft-page-break/> heading</text:p></table:table-cell><table:covered-table-cell/><table:covered-table-cell/></table:table-row></table:table-header-rows>'
                 '<text:soft-page-break/>'
                 '<table:table-row table:style-name="Row"><table:table-cell table:style-name="A" office:value-type="string"><text:p text:style-name="Body">Alpha</text:p></table:table-cell><table:table-cell table:style-name="B" office:value-type="string"><text:p>Beta</text:p></table:table-cell><table:table-cell table:style-name="C" office:value-type="string"><text:p><text:span text:style-name="OldItalic"/></text:p></table:table-cell></table:table-row></table:table>')
        content = CONTENT.replace(TABLE,table)
        fixture(self.p,content)
        self.assertIn("Merged heading",dump(self.p))
        ch=open_editor(self.p)
        save(ch)
        self.assertEqual(xml(self.p),content.encode())
        ch.send("\x1b[B"*2)
        ch.send("\x1bg")
        ch.expect("2 rows x 3 columns")
        ch.send("\x1b[C")
        ch.expect("cell 1,2 -> 1,1")
        ch.send("\r")
        ch.expect("Cell 1,1")
        ch.send("X")
        save(ch)
        payload=xml(self.p)
        self.assertIn("XMerged heading",dump(self.p))
        self.assertIn(b'table:number-columns-spanned="3"',payload)
        self.assertEqual(payload.count(b'<table:covered-table-cell/>'),2)
        self.assertEqual(payload.count(b'<text:soft-page-break/>'),1) # untouched table-level hint
        ch.send("\x1bg")
        ch.expect("Table navigator")
        ch.send("\x1b[B")
        ch.send("r")
        ch.expect("Structure updated")
        save(ch)
        root=ET.fromstring(xml(self.p))
        rows=root.findall(".//table:table-row",NS)
        self.assertEqual(len(rows),3)
        self.assertEqual(rows[-1].attrib,rows[-2].attrib)
        self.assertEqual([c.attrib for c in rows[-1]], [c.attrib for c in rows[-2]])
        self.assertEqual(rows[-1][0][0].attrib,rows[-2][0][0].attrib)
        self.assertTrue(all(not ''.join(c.itertext()) for c in rows[-1]))
        ch.sendcontrol("z")
        ch.expect("Undo")
        save(ch)
        self.assertEqual(xml(self.p),payload)
        quit_editor(ch)

    def test_vertical_merge_typed_cell_and_list_in_cell(self):
        table = ('<table:table table:name="Mixed"><table:table-column table:number-columns-repeated="2"/>'
                 '<table:table-row><table:table-cell table:number-rows-spanned="2"><text:p>Vertical</text:p></table:table-cell><table:table-cell office:value-type="string"><text:list><text:list-item><text:p>Bullet in cell</text:p></text:list-item></text:list></table:table-cell></table:table-row>'
                 '<table:table-row><table:covered-table-cell/><table:table-cell office:value-type="float" office:value="123"><text:p>123</text:p></table:table-cell></table:table-row></table:table>')
        fixture(self.p,CONTENT.replace(TABLE,table))
        self.assertIn("Bullet in cell",dump(self.p))
        self.assertIn("[p: read-only] 123",dump(self.p))
        ch=open_editor(self.p)
        ch.send("\x1b[B"*2)
        ch.send("\x1bg")
        ch.expect("2 rows x 2 columns")
        ch.send("\x1b[B")
        ch.expect("cell 2,1 -> 1,1")
        ch.send("\r")
        ch.expect("Cell 1,1")
        ch.send("\x1bg")
        ch.expect("Table navigator")
        ch.send("\x1b[C\r")
        ch.expect("Cell 1,2")
        ch.send("\x1b[F\rNew item")
        save(ch)
        root=ET.fromstring(xml(self.p))
        imported=root.find(".//table:table",NS)
        self.assertEqual(len(imported.findall(".//text:list-item",NS)),2)
        self.assertIn(b'office:value-type="float" office:value="123"',xml(self.p))
        ch.send("\x1bg")
        ch.expect("Table navigator")
        ch.send("\x1b[B\r")
        ch.expect("READ ONLY")
        ch.send("X")
        ch.expect("Read-only block")
        save(ch)
        self.assertIn(b'<text:p>123</text:p>',xml(self.p))
        quit_editor(ch)

    def test_repeated_grid_is_sparse_and_protected(self):
        table=('<table:table table:name="Repeats"><table:table-column table:number-columns-repeated="3"/>'
               '<table:table-row table:number-rows-repeated="500000"><table:table-cell table:number-columns-repeated="3"><text:p>Repeat</text:p></table:table-cell></table:table-row>'
               '<table:table-row><table:table-cell><text:p>Normal</text:p></table:table-cell><table:table-cell table:number-columns-repeated="2"><text:p>Other</text:p></table:table-cell></table:table-row></table:table>')
        content=CONTENT.replace(TABLE,table)
        fixture(self.p,content)
        text=dump(self.p)
        self.assertLess(len(text),2000)
        self.assertIn("[p: read-only] Repeat",text)
        self.assertIn("Normal",text)
        ch=open_editor(self.p)
        ch.send("\x1b[B"*2)
        ch.send("\x1bg")
        ch.expect("500001 rows x 3 columns")
        ch.send("\x1b[B\x1b[C")
        ch.expect("cell 2,2")
        ch.send("\r")
        ch.expect("READ ONLY")
        ch.send("X")
        ch.expect("Read-only block")
        save(ch)
        self.assertEqual(xml(self.p),content.encode())
        quit_editor(ch)

    def test_wrap_bullets_inside_table_cell(self):
        fixture(self.p)
        ch=open_editor(self.p)
        ch.send("\x1b[B"*2)
        ch.send("\x1bl")
        ch.expect("List type")
        ch.send("\r")
        ch.expect("Structure updated")
        ch.send("\x1b[F\rMore")
        save(ch)
        root=ET.fromstring(xml(self.p))
        table=root.find(".//table:table",NS)
        self.assertEqual(len(table.findall(".//text:list-item",NS)),2)
        ch.send("\x1bl")
        ch.expect("Unwrap simple list")
        ch.send("y\r")
        ch.expect("Structure updated")
        save(ch)
        root=ET.fromstring(xml(self.p))
        table=root.find(".//table:table",NS)
        self.assertIsNone(table.find(".//text:list",NS))
        self.assertEqual(len(table.findall(".//text:p",NS)),2)
        quit_editor(ch)

    def outline_fixture(self, body):
        fixture(self.p, CONTENT.split('<office:text>')[0] + '<office:text>' + body +
                '</office:text></office:body></office:document-content>')

    def test_body_folding_is_view_only(self):
        self.outline_fixture('<text:h text:outline-level="1">Alpha</text:h><text:p>Body A</text:p>'
                             '<text:h text:outline-level="2">Child</text:h><text:p>Child body</text:p>'
                             '<text:h text:outline-level="1">Beta</text:h><text:p>Body B</text:p>')
        original=xml(self.p)
        ch=open_editor(self.p)
        ch.send('\x1b5');ch.expect(r'Section folded \(view only\)')
        save(ch);self.assertEqual(xml(self.p),original)
        ch.send('\x1b9');ch.expect('3:1 ')
        ch.send('\x1b8');ch.expect('1:1 ')
        ch.send('\x1b5');ch.expect(r'Section folded \(view only\)')
        ch.send('X');ch.expect('Sections expanded; repeat key to edit')
        ch.send('X');save(ch)
        self.assertIn(b'XAlpha',xml(self.p))
        ch.sendcontrol('z');ch.expect('Undo');save(ch)
        self.assertEqual(xml(self.p),original);quit_editor(ch)

    def test_outline_pane_resize_and_mouse(self):
        self.outline_fixture('<text:h text:outline-level="1">Alpha</text:h><text:p>Body A</text:p>'
                             '<text:h text:outline-level="1">Beta</text:h><text:p>Body B</text:p>')
        original=xml(self.p)
        ch=open_editor(self.p,dimensions=(25,100))
        ch.send('\x1b7');ch.expect('Outline pane on')
        ch.send('\x1b[<0;6;5M\x1b[<0;6;5m');ch.expect('3:1 ')
        ch.setwinsize(25,45);ch.expect_exact(TITLE)
        ch.send('\x1b8');ch.expect('1:1 ')
        ch.setwinsize(25,100);ch.expect(' Outline')
        ch.send('\x1b7');ch.expect('Outline pane off')
        quit_editor(ch);self.assertEqual(xml(self.p),original)

    def test_reference_navigation(self):
        link='<text:a xlink:href="https://example.org">link</text:a>'
        note='<text:note text:id="n1" text:note-class="footnote"><text:note-citation>1</text:note-citation><text:note-body><text:p>Note</text:p></text:note-body></text:note>'
        end=note.replace('n1','n2').replace('footnote','endnote')
        self.outline_fixture('<text:h text:outline-level="1">Alpha</text:h><text:p>A '+link+note+end+' Z</text:p>')
        original=xml(self.p);ch=open_editor(self.p)
        ch.send('\x1b5');ch.expect('Section folded')
        ch.send('\x1b4');ch.expect('Hyperlink reference')
        ch.send('\x1b4');ch.expect('Footnote reference')
        ch.send('\x1b4');ch.expect('Endnote reference')
        ch.send('\x1b3');ch.expect('Footnote reference')
        ch.send('\x1b3');ch.expect('Hyperlink reference')
        ch.send('\x1b3');ch.expect('No previous reference')
        save(ch);quit_editor(ch);self.assertEqual(xml(self.p),original)

    def test_outline_fold_jump_and_mark(self):
        self.outline_fixture('<text:h text:outline-level="1">Alpha</text:h><text:p>Body A</text:p>'
                             '<text:h text:outline-level="2">Child</text:h><text:p>Child body</text:p>'
                             '<text:h text:outline-level="1">Beta</text:h><text:p>Body B</text:p>')
        original = xml(self.p)
        ch = open_editor(self.p)
        ch.send('\x1by'); ch.expect('1 / 3 visible headings')
        ch.send('\x1b[D'); ch.expect('1 / 2 visible headings')
        ch.send('\x1b[C'); ch.expect('1 / 3 visible headings')
        ch.send('\x1b[B'); ch.expect('2 / 3 visible headings')
        ch.send('\r'); ch.expect('3:1 ')
        ch.send('\x1b9'); ch.expect('5:1 ')
        ch.send('\x1b8'); ch.expect('3:1 ')
        ch.send('\x1by'); ch.expect('2 / 3 visible headings')
        ch.send('m'); ch.expect('Section marked')
        ch.sendcontrol('c'); ch.expect('15 characters, 2 paragraphs copied')
        quit_editor(ch)
        self.assertEqual(xml(self.p), original)

    def test_outline_move_sibling_sections_preserve_xml_and_undo(self):
        first = '<text:h text:outline-level="1">Alpha</text:h><text:p>Body A</text:p>' + LIST + OBJECT
        first += '<text:h text:outline-level="2">Child</text:h><text:p>Child body</text:p>'
        second = '<text:h text:outline-level="1">Beta</text:h>' + TABLE + '<text:p>Body B</text:p>'
        self.outline_fixture(first + '\n' + second)
        original = xml(self.p)
        ch = open_editor(self.p)
        ch.send('\x1by'); ch.expect('Document outline'); ch.send('j'); ch.expect('Section moved')
        save(ch)
        self.assertIn((second + '\n' + first).encode(), xml(self.p))
        with zipfile.ZipFile(self.p) as z:
            self.assertEqual(z.read('Pictures/p.png'), EXTRAS['Pictures/p.png'])
        ch.send('\x1by'); ch.expect('2 / 3 visible headings'); ch.send('u'); ch.expect('Section moved')
        save(ch); self.assertEqual(xml(self.p), original)
        ch.sendcontrol('z'); ch.expect('Undo'); save(ch)
        self.assertIn((second + '\n' + first).encode(), xml(self.p))
        ch.sendcontrol('y'); ch.expect('Redo'); save(ch)
        self.assertEqual(xml(self.p), original)
        quit_editor(ch)

    def test_outline_subtree_levels_and_refuse_barrier(self):
        self.outline_fixture('<text:h text:outline-level="2">Alpha</text:h><text:h text:outline-level="3">Child</text:h>'
                             '<!-- protected boundary --><text:h text:outline-level="2">Beta</text:h>')
        original = xml(self.p)
        ch = open_editor(self.p)
        ch.send('\x1by'); ch.expect('Document outline'); ch.send('j'); ch.expect('protected markup')
        ch.send('\x1by'); ch.expect('Document outline'); ch.send('p'); ch.expect('Section heading levels changed')
        save(ch)
        headings = ET.fromstring(xml(self.p)).findall('.//text:h', NS)
        self.assertEqual([h.get('{%s}outline-level' % TXT) for h in headings], ['1', '2', '2'])
        ch.sendcontrol('z'); ch.expect('Undo'); save(ch); self.assertEqual(xml(self.p), original)
        ch.send('\x1by'); ch.expect('Document outline'); ch.send('d'); ch.expect('Section heading levels changed')
        save(ch)
        headings = ET.fromstring(xml(self.p)).findall('.//text:h', NS)
        self.assertEqual([h.get('{%s}outline-level' % TXT) for h in headings], ['3', '4', '2'])
        quit_editor(ch)

    def test_tree_attribute_and_outline(self):
        content=CONTENT.replace(UNT, '<text:h text:outline-level="2">Heading</text:h>')
        fixture(self.p,content)
        ch=open_editor(self.p)
        ch.send("\x1by")
        ch.expect("Document outline")
        ch.send("-")
        ch.expect("Heading level changed")
        save(ch)
        self.assertEqual(ET.fromstring(xml(self.p)).find(".//text:h",NS).attrib["{"+TXT+"}outline-level"],"1")
        ch.send("\x1bt")
        ch.expect("ODT structure")
        # content.xml, document-content, automatic-styles, body, text,
        # first p, then the heading.
        ch.send("\x1b[B"*6)
        ch.send("a")
        ch.expect("XML node attributes")
        ch.expect("outline-level")
        ch.send("\x1b")
        ch.expect("Attribute number")
        ch.send("1\r")
        ch.expect("New value")
        ch.sendcontrol("u")
        ch.send("3\r")
        ch.expect("Structure updated")
        save(ch)
        self.assertEqual(ET.fromstring(xml(self.p)).find(".//text:h",NS).attrib["{"+TXT+"}outline-level"],"3")
        ch.sendcontrol("z")
        ch.expect("Undo")
        save(ch)
        self.assertEqual(ET.fromstring(xml(self.p)).find(".//text:h",NS).attrib["{"+TXT+"}outline-level"],"1")
        quit_editor(ch)

    def test_signed_rejected(self):
        fixture(self.p, extra={"META-INF/documentsignatures.xml": b"<signature/>"})
        p = subprocess.run([EXE, "--dump", str(self.p)], capture_output=True, text=True)
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("Signed ODT", p.stderr)

    def test_phase1_outline_numbering_native_and_undo(self):
        prefix=CONTENT.split("<office:text>")[0]+"<office:text>"
        headings=[(1,"First"),(2,"Second"),(3,"Third"),(4,"Fourth"),(2,"Another"),(1,"Next")]
        content=prefix+"".join(f'<text:h text:outline-level="{n}">{t}</text:h>' for n,t in headings)+                "</office:text></office:body></office:document-content>"
        fixture(self.p,content)
        ch=open_editor(self.p,dimensions=(32,100))
        ch.send("\x1bmo");ch.expect("Document numbering")
        ch.send("\r");ch.expect("Document numbering updated")
        save(ch)
        self.assertEqual(xml(self.p),content.encode())
        with zipfile.ZipFile(self.p) as z:
            styles=ET.fromstring(z.read("styles.xml"))
            rules=styles.findall(".//text:outline-level-style",NS)
            self.assertEqual(len(rules),10)
            mappings={x.get(f"{{{STY}}}default-outline-level") for x in styles.findall(".//style:style",NS)}
            self.assertTrue(set(map(str,range(1,11))).issubset(mappings))
            self.assertEqual(rules[3].get(f"{{{TXT}}}display-levels"),"4")
        text=subprocess.check_output([EXE,"--text",str(self.p)],text=True)
        for line in ("1. First","1.1. Second","1.1.1. Third","1.1.1.1. Fourth","1.2. Another","2. Next"):
            self.assertIn(line,text)
        ps=subprocess.check_output([EXE,"--postscript",str(self.p)])
        self.assertIn(b"1.1.1.1.",ps)
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        self.assertNotIn("1. First",subprocess.check_output([EXE,"--text",str(self.p)],text=True))
        ch.sendcontrol("y");ch.expect("Redo");save(ch)
        self.assertIn("1.1.1.1. Fourth",subprocess.check_output([EXE,"--text",str(self.p)],text=True))
        quit_editor(ch)

    def test_phase1_imported_outline_level_edit_preserves_geometry(self):
        prefix=CONTENT.split("<office:text>")[0]+"<office:text>"
        content=prefix+'<text:h text:outline-level="1">Root</text:h><text:h text:outline-level="2">Child</text:h>'+                '</office:text></office:body></office:document-content>'
        geometry='<style:list-level-properties text:space-before="0.5in"/>'
        rule=('<text:outline-style xmlns:text="'+TXT+'" style:name="ImportedOutline">'
              '<text:outline-level-style-number text:level="1" style:num-format="I" style:num-suffix="."/>'
              '<text:outline-level-style-number text:level="2" style:num-format="1" text:display-levels="2" '
              'style:num-suffix=".">'+geometry+'</text:outline-level-style-number></text:outline-style>')
        styles=STYLES.replace("</office:styles>",rule+"</office:styles>")
        fixture(self.p,content,{"styles.xml":styles.encode()})
        ch=open_editor(self.p,dimensions=(32,100))
        ch.send("\x1bmo");ch.expect("Document numbering")
        ch.send("\x1b[B"*3+"\r");ch.expect("Outline level properties")
        ch.send("\t\t");ch.sendcontrol("u");ch.send("5\r")
        ch.expect("Document numbering updated");save(ch)
        with zipfile.ZipFile(self.p) as z:
            new=z.read("styles.xml")
            self.assertIn(geometry.encode(),new)
            self.assertNotIn(b"outline-level-style-number",new)
            self.assertIn(b'style:num-format="I"',new)
        self.assertIn("I.5. Child",subprocess.check_output([EXE,"--text",str(self.p)],text=True))
        quit_editor(ch)

    def test_phase1_sequence_reorders_with_outline(self):
        prefix=CONTENT.split("<office:text>")[0]+"<office:text>"
        decl='<text:sequence-decls><text:sequence-decl text:name="Figure" text:display-outline-level="0"/></text:sequence-decls>'
        def section(title,n):
            return (f'<text:h text:outline-level="1">{title}</text:h><text:p>{title} figure '
                    f'<text:sequence xmlns:ooow="http://openoffice.org/2004/writer" '
                    f'text:name="Figure" text:ref-name="seq{n}" style:num-format="1" '
                    f'text:formula="ooow:Figure+1">{n}</text:sequence></text:p>')
        content=prefix+decl+section("One",1)+section("Two",2)+"</office:text></office:body></office:document-content>"
        fixture(self.p,content)
        ch=open_editor(self.p,dimensions=(32,100))
        ch.send("\x1by");ch.expect("Document outline")
        ch.send("j");ch.expect("Section moved")
        ch.send("\x1b");save(ch)
        root=ET.fromstring(xml(self.p))
        self.assertEqual([x.text for x in root.findall(".//text:h",NS)],["Two","One"])
        self.assertEqual([x.text for x in root.findall(".//text:sequence",NS)],["1","2"])
        self.assertEqual([x.get(f"{{{TXT}}}ref-name") for x in root.findall(".//text:sequence",NS)],["seq2","seq1"])
        ch.sendcontrol("z");ch.expect("Undo");save(ch)
        self.assertEqual(xml(self.p),content.encode())
        quit_editor(ch)

    def test_phase1_bookmarks_fields_and_counters(self):
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send("Alpha")
        ch.send("\x1bnk");ch.expect("Bookmark name")
        ch.send("Anchor_1\r");ch.expect("Bookmark inserted")
        ch.send("\x1b[1;5F")
        ch.send("\x1bnv");ch.expect("Insert counter field")
        ch.send("\r");ch.expect("Counter name")
        ch.send("Figure\r");ch.expect("Counter field inserted")
        ch.send("\x1b[1;5F")
        ch.send("\x1bnv");ch.expect("Insert counter field")
        ch.send("\x1b[B\r");ch.expect("Counter field inserted")
        ch.send("\x1b[1;5F")
        ch.send("\x1bnd");ch.expect("Insert document field")
        ch.send("\x1b[B"*4+"\r");ch.expect("Document field inserted")
        save(ch)
        root=ET.fromstring(xml(self.p))
        self.assertEqual(root.find(".//text:bookmark",NS).get(f"{{{TXT}}}name"),"Anchor_1")
        self.assertEqual(root.find(".//text:sequence-decl",NS).get(f"{{{TXT}}}name"),"Figure")
        self.assertEqual([x.text for x in root.findall(".//text:sequence",NS)],["1","2"])
        self.assertEqual(root.find(".//text:word-count",NS).text,"1")
        self.assertNotIn("Bookmark",subprocess.check_output([EXE,"--text",str(self.p)],text=True))
        ps=subprocess.check_output([EXE,"--postscript",str(self.p)])
        self.assertNotIn(b"Bookmark",ps)
        ch.send("\x1bvb");ch.expect("Bookmarks and named anchors")
        ch.send("\r");ch.expect("Bookmark: Anchor_1")
        ch.send("\x1b[1;5F");ch.send(" Beta")
        ch.send("\x1bew");ch.expect("Fields updated")
        save(ch)
        root=ET.fromstring(xml(self.p))
        self.assertEqual(root.find(".//text:word-count",NS).text,"2")
        quit_editor(ch)

    def test_phase2_caption_and_reference(self):
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send("\x1bnn");ch.expect("Numbered caption")
        ch.send("\r");ch.expect("Caption text")
        ch.send("A test figure\r");ch.expect("Numbered caption inserted")
        ch.send("\x1b[1;5F");ch.send("\rSee ")
        ch.send("\x1bnx");ch.expect("Insert cross-reference")
        ch.send("\r");ch.expect("Cross-reference inserted")
        save(ch)
        root=ET.fromstring(xml(self.p))
        seq=root.find(".//text:sequence",NS)
        ref=root.find(".//text:sequence-ref",NS)
        self.assertEqual(seq.text,"1")
        self.assertEqual(ref.text,"1")
        self.assertEqual(seq.get(f"{{{TXT}}}ref-name"),ref.get(f"{{{TXT}}}ref-name"))
        self.assertIn("A test figure",subprocess.check_output([EXE,"--text",str(self.p)],text=True))
        quit_editor(ch)

    def test_phase2_numbered_picture_caption(self):
        image=self.p.with_name('figure.png');image.write_bytes(self.raster_png(2,1))
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send('\x1bnm');ch.expect('Insert PNG/JPEG file:');ch.send(str(image)+'\r')
        ch.expect('Image width');ch.sendcontrol('u');ch.send('2in\r');ch.expect('Structure updated')
        ch.send('\x1bnn');ch.expect('Numbered caption');ch.send('\r');ch.expect('Caption text')
        ch.send('A picture\r');ch.expect('Numbered caption inserted');save(ch)
        root=ET.fromstring(xml(self.p))
        paragraphs=root.findall('./office:body/office:text/text:p',NS)
        self.assertEqual(len(paragraphs),2)
        self.assertIsNotNone(paragraphs[1].find('text:sequence',NS))
        quit_editor(ch)

    def test_phase2_counter_scope_dialog(self):
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send('\x1bnv');ch.expect('Insert counter field');ch.send('\r');ch.expect('Counter name')
        ch.send('Figure\r');ch.expect('Counter field inserted')
        ch.send('\x1bmq');ch.expect('Named sequence counters');ch.send('\x1b[B\r')
        ch.expect('Counter numbering properties')
        ch.sendcontrol('u');ch.send('2\t');ch.sendcontrol('u');ch.send('-\r')
        ch.expect('Counter numbering updated');save(ch)
        decl=ET.fromstring(xml(self.p)).find('.//text:sequence-decl',NS)
        self.assertEqual(decl.get(f'{{{TXT}}}display-outline-level'),'2')
        self.assertEqual(decl.get(f'{{{TXT}}}separation-character'),'-')
        quit_editor(ch)

    def test_phase2_chapter_scope_and_forward_reference(self):
        prefix=CONTENT.split("<office:text>")[0]+"<office:text>"
        decl='<text:sequence-decls><text:sequence-decl text:name="Figure" text:display-outline-level="1" text:separation-character="-"/></text:sequence-decls>'
        def seq(n):
            return (f'<text:p>Figure <text:sequence xmlns:ooow="http://openoffice.org/2004/writer" '
                    f'text:name="Figure" text:ref-name="seq{n}" style:num-format="1" '
                    f'text:formula="ooow:Figure+1">99</text:sequence></text:p>')
        ref='<text:p>See <text:sequence-ref text:ref-name="seq3" text:reference-format="value">99</text:sequence-ref></text:p>'
        content=prefix+decl+ref+'<text:h text:outline-level="1">One</text:h>'+seq(1)+seq(2)+ '<text:h text:outline-level="1">Two</text:h>'+seq(3)+"</office:text></office:body></office:document-content>"
        fixture(self.p,content)
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send("\x1bmo");ch.expect("Document numbering");ch.send("\r");ch.expect("Document numbering updated")
        ch.send("\x1bew");ch.expect("Fields updated")
        save(ch)
        root=ET.fromstring(xml(self.p))
        self.assertEqual([x.text for x in root.findall(".//text:sequence",NS)],["1-1","1-2","2-1"])
        self.assertEqual(root.find(".//text:sequence-ref",NS).text,"2-1")
        quit_editor(ch)

    def test_phase3_caption_indexes_and_print_page_numbers(self):
        prefix=CONTENT.split("<office:text>")[0]+"<office:text>"
        decl='<text:sequence-decls>'+''.join(f'<text:sequence-decl text:name="{cat}" text:display-outline-level="0"/>' for cat in ("Figure","Table"))+'</text:sequence-decls>'
        def caption(cat,ident,description):
            return (f'<text:p>{cat} <text:sequence xmlns:ooow="http://openoffice.org/2004/writer" '
                    f'text:name="{cat}" text:ref-name="{ident}" style:num-format="1" '
                    f'text:formula="ooow:{cat}+1">1</text:sequence>: {description}</text:p>')
        content=prefix+decl+'<text:p>Intro</text:p><text:h text:outline-level="1">Chapter</text:h>'+caption("Figure","fig","Diagram")+'<text:p>Filler</text:p>'*90+caption("Table","tab","Results")+'</office:text></office:body></office:document-content>'
        fixture(self.p,content)
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send('\x1bny');ch.expect('List of Figures inserted: 1 captions')
        ch.send('\x1bnz');ch.expect('List of Tables inserted: 1 captions')
        ch.send('\x1bnc');ch.expect('Contents depth');ch.send('\r');ch.expect('Contents inserted: 1 headings')
        save(ch);quit_editor(ch)
        root=ET.fromstring(xml(self.p))
        self.assertIsNotNone(root.find('.//text:illustration-index/text:illustration-index-source',NS))
        self.assertIsNotNone(root.find('.//text:table-index/text:table-index-source',NS))
        ps=subprocess.check_output([EXE,'--postscript',str(self.p)])
        self.assertIn(b'(List of Figures) show',ps)
        self.assertIn(b'(List of Tables) show',ps)
        self.assertIn(b'(Contents) show',ps)
        import re
        self.assertRegex(ps,re.compile(rb'\(Table 1: Results\) show.*?\([.]+\) show.*?\([2-9]\) show',re.S))

    def test_phase3_page_count_footer(self):
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send('First\rSecond');ch.send('\x1bng');ch.expect('Page break before paragraph')
        ch.send('\x1bno');ch.expect('Footer text')
        ch.send('Page \t'+'\x1b[C'*3+'\r');ch.expect('Footer updated');save(ch)
        with zipfile.ZipFile(self.p) as z:
            root=ET.fromstring(z.read('styles.xml'))
        self.assertIsNotNone(root.find('.//text:page-number',NS))
        self.assertIsNotNone(root.find('.//text:page-count',NS))
        ps=subprocess.check_output([EXE,'--postscript',str(self.p)])
        self.assertIn(b'(Page 1 of 2) show',ps)
        self.assertIn(b'(Page 2 of 2) show',ps)
        ch.send('\x1bno');ch.expect('Footer text');ch.send('\r');ch.expect('Header/footer unchanged')
        quit_editor(ch)

    def test_phase3_native_page_and_caption_text_references(self):
        prefix=CONTENT.split("<office:text>")[0]+"<office:text>"
        decl='<text:sequence-decls><text:sequence-decl text:name="Figure" text:display-outline-level="0"/></text:sequence-decls>'
        caption='<text:p>Figure <text:sequence xmlns:ooow="http://openoffice.org/2004/writer" text:name="Figure" text:ref-name="fig" style:num-format="1" text:formula="ooow:Figure+1">1</text:sequence>: Diagram</text:p>'
        fixture(self.p,prefix+decl+'<text:p>See </text:p>'+'<text:p>Filler</text:p>'*90+caption+'</office:text></office:body></office:document-content>')
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send('\x1b[F');ch.send('\x1bnj');ch.expect('Insert page reference')
        ch.send('\r');ch.expect('Cross-reference inserted')
        ch.send('\x1b[F');ch.send('\x1bnw');ch.expect('Insert caption text reference')
        ch.send('\r');ch.expect('Cross-reference inserted')
        save(ch);quit_editor(ch)
        root=ET.fromstring(xml(self.p))
        refs=root.findall('.//text:sequence-ref',NS)
        self.assertEqual([x.get(f'{{{TXT}}}reference-format') for x in refs],['page','text'])
        self.assertEqual(refs[1].text,'Figure 1: Diagram')
        ps=subprocess.check_output([EXE,'--postscript',str(self.p)])
        import re
        pages=re.split(rb'%%Page: (\d+) \d+\n',ps)
        target=int(pages[-2])
        self.assertRegex(pages[2],re.compile(rb'\(See *\) show.*?\('+str(target).encode()+rb'\) show',re.S))

    def test_phase6_range_bookmark_and_reference(self):
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send("Selected")
        ch.sendcontrol("a")
        ch.send("\x1bnk");ch.expect("Bookmark name")
        ch.send("Range1\r");ch.expect("Range bookmark inserted")
        ch.send("\x1b[1;5F");ch.send("\rSee ")
        ch.send("\x1bnw");ch.expect("Insert caption text reference")
        ch.send("\r");ch.expect("Cross-reference inserted")
        save(ch)
        root=ET.fromstring(xml(self.p))
        self.assertEqual(root.find(".//text:bookmark-start",NS).get(f"{{{TXT}}}name"),"Range1")
        self.assertEqual(root.find(".//text:bookmark-end",NS).get(f"{{{TXT}}}name"),"Range1")
        self.assertEqual(root.find(".//text:bookmark-ref",NS).text,"Selected")
        self.assertNotIn("Bookmark",subprocess.check_output([EXE,"--text",str(self.p)],text=True))
        quit_editor(ch)

    def test_phase6_counter_rename_preserves_reference(self):
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send("\x1bnv");ch.expect("Insert counter field");ch.send("\r")
        ch.expect("Counter name");ch.send("OldCounter\r");ch.expect("Counter field inserted")
        ch.send("\x1b[1;5F");ch.send("\rSee ")
        ch.send("\x1bnx");ch.expect("Insert cross-reference");ch.send("\r")
        ch.expect("Cross-reference inserted")
        ch.send("\x1bmq");ch.expect("Named sequence counters");ch.send("\x1b[B\r")
        ch.expect("Counter numbering properties")
        ch.send("\t\t\x1b[C\tNewCounter\r")
        ch.expect("Apply counter change");ch.send("\x1b[C\r");ch.expect("Counter updated")
        save(ch)
        root=ET.fromstring(xml(self.p))
        seq=root.find(".//text:sequence",NS)
        ref=root.find(".//text:sequence-ref",NS)
        self.assertEqual(seq.get(f"{{{TXT}}}name"),"NewCounter")
        self.assertEqual(seq.get(f"{{{TXT}}}formula"),"ooow:NewCounter+1")
        self.assertEqual(seq.get(f"{{{TXT}}}ref-name"),ref.get(f"{{{TXT}}}ref-name"))
        quit_editor(ch)

    def test_phase6_update_owned_indexes_and_integrity(self):
        prefix=CONTENT.split("<office:text>")[0]+"<office:text>"
        fixture(self.p,prefix+'<text:h text:outline-level="1">Alpha</text:h></office:text></office:body></office:document-content>')
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send("\x1bnc");ch.expect("Contents depth");ch.send("\r")
        ch.expect("Contents inserted")
        ch.send("\x1b[1;5F");ch.send(" changed")
        ch.send("\x1bew");ch.expect("index caches refreshed")
        save(ch)
        root=ET.fromstring(xml(self.p))
        body=root.find(".//text:table-of-content/text:index-body",NS)
        self.assertIn("changed","".join(body.itertext()))
        quit_editor(ch)

    def test_phase6_running_chapter(self):
        prefix=CONTENT.split("<office:text>")[0]+"<office:text>"
        fixture(self.p,prefix+'<text:h text:outline-level="1">Alpha chapter</text:h><text:p>Body</text:p></office:text></office:body></office:document-content>', {'styles.xml':STYLES.replace('</office:document-styles>','<office:master-styles><style:master-page style:name="Standard"/></office:master-styles></office:document-styles>').encode()})
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send("\x1bni");ch.expect("Header text")
        ch.send("\t\t\t\x1b[C\r");ch.expect("Header updated")
        save(ch);quit_editor(ch)
        with zipfile.ZipFile(self.p) as z:
            root=ET.fromstring(z.read("styles.xml"))
        self.assertEqual(root.find(".//text:chapter",NS).get(f"{{{TXT}}}display"),"name")
        ps=subprocess.check_output([EXE,"--postscript",str(self.p)])
        self.assertGreaterEqual(ps.count(b"(Alpha chapter) show"),2)

    def test_phase5_text_frame_insert_edit_render_undo(self):
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send("Before");ch.send("\x1bnq");ch.expect("Insert text frame")
        ch.send("\t\tBox text & detail\r");ch.expect("Text frame updated");save(ch)
        before=xml(self.p)
        root=ET.fromstring(before)
        frame=root.find(".//draw:frame",NS)
        self.assertEqual(frame.get(f"{{{TXT}}}anchor-type"),"as-char")
        self.assertIn("Box",ET.tostring(frame).decode())
        ps=subprocess.check_output([EXE,"--postscript",str(self.p)])
        self.assertIn(b"(Box text & detail) show",ps)
        ch.send("\x1bnq");ch.expect("Text frame properties")
        ch.send("\t\t");ch.sendcontrol("u");ch.send("Edited text\r");ch.expect("Text frame updated")
        save(ch);self.assertIn(b"Edited",xml(self.p))
        ch.sendcontrol("z");ch.expect("Undo");save(ch);self.assertEqual(xml(self.p),before)
        quit_editor(ch)

    def test_phase5_writer_resaved_index_cache_is_visible(self):
        prefix=CONTENT.split("<office:text>")[0]+"<office:text>"
        idx='<text:illustration-index text:name="Oddtext Figures" text:protected="true"><text:illustration-index-source text:caption-sequence-name="Figure" text:caption-sequence-format="text"/><text:index-body><text:index-title text:name="Oddtext Figures"><text:p>List of Figures</text:p></text:index-title><text:p text:style-name="Body">Cached figure</text:p></text:index-body></text:illustration-index>'
        fixture(self.p,prefix+idx+"<text:p>Body</text:p></office:text></office:body></office:document-content>")
        original=xml(self.p)
        self.assertIn("Cached figure",subprocess.check_output([EXE,"--text",str(self.p)],text=True))
        ch=open_editor(self.p,dimensions=(35,110))
        ch.send("\x1bny");ch.expect("Rebuild Writer-resaved index cache")
        ch.send("\x1b[C\r");ch.expect("List of Figures refreshed")
        save(ch);self.assertIn(b"Oddtext unpaginated cache",xml(self.p))
        ch.sendcontrol("z");ch.expect("Undo");save(ch);self.assertEqual(xml(self.p),original)
        quit_editor(ch)

    def test_unsupported_inline_preserved(self):
        content = CONTENT.replace("Hello ", "<text:variable-get text:name='unsupported'>value</text:variable-get>Hello ")
        fixture(self.p, content)
        ch = open_editor(self.p)
        ch.send("X")
        ch.expect("Read-only block")
        save(ch)
        quit_editor(ch)
        self.assertEqual(xml(self.p), content.encode())

    def test_menu_commands_and_new_open(self):
        ch = open_editor(self.p)
        ch.send("\x1bm" + "b")
        ch.expect("Bold on")
        ch.send("Dogfood")
        ch.send("\x1bf" + "s")
        ch.expect("Saved ")
        self.assertIn(b'fo:font-weight="bold"', xml(self.p))
        ch.send("\x1bf" + "n")
        ch.expect("New ODT document")
        ch.send("Discard me")
        ch.send("\x1bf" + "o")
        ch.expect("Open ODT / text:")
        ch.send(str(self.p) + "\r")
        ch.expect("Save changes?")
        ch.send("c")
        ch.send("\x1bf" + "o")
        ch.expect("Open ODT / text:")
        ch.send(str(self.p) + "\r")
        ch.expect("Save changes?")
        ch.send("o")
        ch.expect("Opened ODT")
        ch.send("\x1b;" + "\x1b[C" + "\x1b[C" + "\x1b[C" + "i")
        ch.expect("Italic on")
        quit_editor(ch)
        self.assertEqual(dump(self.p).strip(), "Dogfood")

    def test_custom_bindings_and_reload(self):
        cfg = self.p.parent / "custom.rc"
        cfg.write_text("theme = terminal\nmouse = off\nbind.save = Alt-Z\nbind.reveal = Alt-S\n")
        ch = open_editor(self.p, cfg)
        ch.send("One")
        ch.send("\x1bs")
        ch.expect("Reveal Codes on")
        ch.send("\x1bz")
        ch.expect("Saved ")
        cfg.write_text("theme = amber\nmouse = off\nbind.save = Alt-W\nbind.quit = Alt-Q\n")
        ch.send("\x1bo" + "r")
        ch.expect("Preferences reloaded")
        ch.send("\x1b[1;5F" + " two")
        ch.send("\x1bw")
        ch.expect("Saved ")
        ch.send("\x1bq")
        ch.expect(pexpect.EOF)
        ch.close()
        self.assertEqual(ch.exitstatus, 0)
        self.assertIn("One two", dump(self.p))
        # Last assignment wins, including conflicts with untouched defaults.
        effective = subprocess.check_output([EXE, "--keybindings"], text=True,
                    env={**os.environ,"ODDTEXT_CONFIG":str(cfg)})
        self.assertIn("bind.save = Alt-W", effective)
        self.assertIn("bind.save-as = F8", effective)

    def test_mouse_menu_drag_and_theme(self):
        ch = open_editor(self.p)
        ch.send("abcdef")
        # row 3, column 3 at first glyph; drag to column 6
        ch.send("\x1b[<0;3;3M\x1b[<32;6;3M\x1b[<0;6;3m")
        ch.sendcontrol("c")
        ch.expect("3 characters copied")
        ch.send("\x1b[F")
        ch.sendcontrol("v")
        ch.expect("Pasted 3 characters")
        # File menu first item at row 4, Save is third at row 6.
        ch.send("\x1b[<0;2;2M\x1b[<0;2;2m")
        ch.send("\x1b[<0;5;6M\x1b[<0;5;6m")
        ch.expect("Saved ")
        ch.send("\x1bo" + "t")
        ch.expect("Colour theme")
        ch.send("\x1b[B\r")
        ch.expect("Theme: terminal")
        ch.send("\x1bq")
        ch.expect(pexpect.EOF)
        ch.close()
        self.assertEqual(ch.exitstatus, 0)
        self.assertEqual(dump(self.p).strip(), "abcdefabc")

    def test_menu_table_and_narrow_resize(self):
        ch = open_editor(self.p, dimensions=(10,30))
        ch.send("\x1bn" + "a")
        ch.expect("Insert table")
        ch.sendcontrol("u")
        ch.send("2\t\x15"+"2\r")
        ch.expect("Structure updated")
        ch.setwinsize(25,80)
        ch.send("\x1ba" + "r")
        ch.expect("Structure updated")
        save(ch)
        quit_editor(ch)
        root = ET.fromstring(xml(self.p))
        self.assertEqual(len(root.findall(".//table:table-row",NS)),3)

    def test_spell_check_styles_suggestions_ignore_and_undo(self):
        prefix = CONTENT.split("<office:text>")[0] + "<office:text>"
        body = ('<text:p><text:span text:style-name="OldItalic">Teh</text:span> wrld '
                'mis<text:span text:style-name="OldItalic">pell</text:span> '
                'froot froot Café don’t</text:p>')
        fixture(self.p, prefix + body + '</office:text></office:body></office:document-content>')
        dictionary = self.p.with_name("words")
        dictionary.write_text("the\nworld\ncafé\ndon't\nTHE\n", encoding="utf-8")
        original = dictionary.read_bytes()
        config = self.p.with_name("config")
        config.write_text("spell_dictionary = " + str(dictionary) + "\n")
        ch = open_editor(self.p, config=config, dimensions=(25,100))
        ch.send("\x1bes")
        ch.expect("Spell: Teh")
        ch.expect("1:The")
        ch.send("1")
        ch.expect("Spell: wrld")
        ch.expect("1:world")
        ch.send("r")
        ch.expect("Replace word with:")
        ch.sendcontrol("u")
        ch.send("world\r")
        ch.expect("Spell: froot")
        ch.send("i")
        ch.expect("Spell complete: 3 flagged, 2 corrected, 1 mixed/protected skipped")
        ch.sendcontrol("z")
        ch.expect("Undo")
        self.assertIn("wrld", ch.before)
        ch.sendcontrol("y")
        ch.expect("Redo")
        save(ch)
        quit_editor(ch)
        root = ET.fromstring(xml(self.p))
        para = root.find(".//text:p", NS)
        span = para.find("text:span", NS)
        self.assertEqual(span.text, "The")
        self.assertEqual(span.get(f"{{{TXT}}}style-name"), "OldItalic")
        self.assertIn("The world mispell froot froot Café don’t", dump(self.p))
        self.assertEqual(dictionary.read_bytes(), original)

    def test_spell_missing_dictionary_and_cancel_without_save(self):
        p = self.p.with_suffix(".txt")
        p.write_text("Teh typo", encoding="utf-8")
        dictionary = self.p.with_name("words")
        config = self.p.with_name("config")
        config.write_text("spell_dictionary = " + str(dictionary) + "\n")
        ch = open_editor(p, config=config, dimensions=(25,90))
        ch.send("\x1bes")
        ch.expect("Cannot read spelling word list")
        quit_editor(ch)
        dictionary.write_bytes(b"the\r\n# comment\nword")
        ch = open_editor(p, config=config, dimensions=(25,90))
        ch.send("\x1bes")
        ch.expect("Spell: Teh")
        ch.expect("1:The")
        ch.send("1")
        ch.expect("Spell: typo")
        ch.send("\x1b")
        ch.expect("Spell stopped: 2 flagged, 1 corrected")
        save(ch)
        quit_editor(ch)
        self.assertEqual(p.read_text(), "The typo")

    def test_spell_dictionary_invalid_or_oversized(self):
        p = self.p.with_suffix(".txt")
        p.write_text("Test")
        dictionary = self.p.with_name("words")
        config = self.p.with_name("config")
        config.write_text("spell_dictionary = " + str(dictionary) + "\n")
        dictionary.write_bytes(b"# comment\n\n123\n")
        ch = open_editor(p, config=config)
        ch.send("\x1bes")
        ch.expect("contains no usable words")
        quit_editor(ch)
        with dictionary.open("wb") as f:
            f.truncate(4*1024*1024+1)
        ch = open_editor(p, config=config)
        ch.send("\x1bes")
        ch.expect("exceeds 4 MiB limit")
        quit_editor(ch)

    def test_config_template_round_trip(self):
        cfg = self.p.parent / "template.rc"
        shared = self.p.parent / "suite.rc"
        # Both configuration layers must be isolated from the developer's
        # actual preferences, including the legacy autosave override.
        env = dict(os.environ, HOME=str(self.p.parent),
                   ODDOFFICE_CONFIG=str(shared), ODDTEXT_CONFIG=str(cfg))
        env.pop("ODDTEXT_AUTOSAVE_SECONDS", None)
        template = subprocess.check_output([EXE,"--default-config"],text=True,env=env)
        cfg.write_text(template)

        def effective_config():
            p = subprocess.run([EXE,"--keybindings"],capture_output=True,
                               text=True,env=env,check=True)
            self.assertEqual(p.stderr,"")
            return p.stdout

        self.assertEqual(effective_config(),template)

        # Export effective preferences containing shared palette overrides,
        # then load that export without the shared file.
        shared.write_text("palette.classic.normal.fg = yellow\n"
                          "palette.classic.normal.bg = blue\n")
        customized = effective_config()
        self.assertIn("palette.classic.normal = 0;33;44\n",customized)
        cfg.write_text(customized)
        shared.unlink()
        self.assertEqual(effective_config(),customized)

    def test_vt100_and_border_fallbacks(self):
        cfg = self.p.parent / "border.rc"
        cfg.write_text("borders = vt100\n")
        ch = open_editor(self.p, cfg)
        ch.send("\x1bf")
        ch.expect_exact("\x1b(0l\x1b(B")
        ch.expect_exact("\x1b(0q")
        ch.expect_exact("\x1b(B")
        ch.send("\x1b")
        ch.expect_exact("\x1b[?25h")
        ch.send("\x1bo" + "l")
        ch.expect("Line drawing")
        ch.send("\x1b[B\r")
        ch.expect("Line drawing: unicode")
        ch.send("\x1bf")
        ch.expect_exact("┌─")
        ch.send("\x1b")
        ch.expect_exact("\x1b[?25h")
        ch.send("\x1bo" + "l")
        ch.expect("Line drawing")
        ch.send("\x1b[B\r")
        ch.expect("Line drawing: ascii")
        ch.send("\x1bf")
        ch.expect_exact("+-----")
        ch.send("\x1b")
        ch.expect_exact("\x1b[?25h")
        quit_editor(ch)

    def test_file_chooser_keyboard_directory_and_save_as(self):
        fixture(self.p)
        sub = self.p.parent / "A folder"
        sub.mkdir()
        target = sub / "résumé.ODT"
        fixture(target, CONTENT.replace("Hello ", "Imported "))
        (sub / "ignore.txt").write_text("not ODT")
        ch = open_editor(self.p)
        ch.sendcontrol("o")
        ch.expect("Open ODT / text:")
        ch.expect("A folder")
        ch.send("\x1b[H\x1b[B\r")
        ch.expect("résumé.ODT")
        ch.send("\x1b[B\x1b[B\r")
        ch.expect("Opened ODT")
        ch.send("\x1bw")
        ch.expect("Save as:")
        ch.sendcontrol("u")
        ch.send("new résumé.odt\r")
        ch.expect("Saved ")
        quit_editor(ch)
        self.assertIn("Imported", dump(sub / "new résumé.odt"))
        self.assertIn("Hello", dump(self.p))

    def test_chooser_overwrite_guard_and_filters(self):
        fixture(self.p)
        other = self.p.parent / "other.odt"
        fixture(other)
        before = other.read_bytes()
        (self.p.parent / ".hidden.odt").write_bytes(before)
        (self.p.parent / "notes.txt").write_text("plain")
        ch = open_editor(self.p)
        ch.send("\x1bw")
        ch.expect("Save as:")
        ch.expect("notes.txt")
        ch.sendcontrol("u")
        ch.send("other.odt\r")
        ch.expect("Destination exists")
        ch.send("\x1ba")
        ch.expect("All files")
        ch.send("\x1bh")
        ch.expect(".hidden.odt")
        ch.sendcontrol("u")
        ch.send("missing/fail.odt\r")
        ch.expect("Destination directory does not exist")
        ch.sendcontrol("u")
        ch.send("copyx.odt\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x1b[3~\r")
        ch.expect("Saved ")
        quit_editor(ch)
        self.assertTrue((self.p.parent / "copy.odt").is_file())
        self.assertEqual(other.read_bytes(), before)

    def test_chooser_mouse_and_cancel_resize(self):
        fixture(self.p)
        sub = self.p.parent / "Folder"
        sub.mkdir()
        target = sub / "target.odt"
        fixture(target, CONTENT.replace("Hello ", "Mouse opened "))
        ch = open_editor(self.p)
        ch.sendcontrol("o")
        ch.expect("Open ODT / text:")
        # 80x25: dialog y=3, list starts y=6; parent, folder, current file.
        ch.send("\x1b[<0;12;7M\x1b[<0;12;7m"*2)
        ch.expect("target.odt")
        ch.send("\x1b[<0;12;7M\x1b[<0;12;7m"*2)
        ch.expect("Opened ODT")
        ch.send("\x1bw")
        ch.expect("Save as:")
        ch.setwinsize(10,30)
        ch.send("\x1b")
        ch.expect("Save cancelled")
        quit_editor(ch)
        self.assertIn("Mouse opened", dump(target))

    def test_untitled_save_chooser(self):
        ch = pexpect.spawn(EXE, [], encoding="utf-8", timeout=6, cwd=str(self.p.parent),
                  dimensions=(25,80), env={**os.environ,"TERM":"xterm","LC_ALL":"C.UTF-8","ODDTEXT_CONFIG":"/dev/null"})
        ch.expect("New ODT document")
        ch.send("Dogfood")
        ch.sendcontrol("s")
        ch.expect("Save as:")
        ch.send("untitled.odt\r")
        ch.expect("Saved ")
        quit_editor(ch)
        self.assertEqual(dump(self.p.parent / "untitled.odt").strip(),"Dogfood")

    def test_text_editor_view_width_toggle_and_roundtrip(self):
        # Use a line without word boundaries, so wraps are unambiguous.
        line = "0123456789" * 24
        p = self.p.with_suffix(".txt")
        original = (line + "\r\nnext\r\n").encode()
        p.write_bytes(original)
        ch = open_editor(p, dimensions=(25, 120), home=p.parent)
        self.assertIn(line[:119], ch.before)
        ch.send("\x1bv")
        ch.expect_exact("Text editor vie")
        self.assertIn("•", ch.before)
        ch.send("w")
        ch.expect_exact("Text editor view off")
        frame = ch.before.rsplit("\x1b[?25l", 1)[-1]
        self.assertIn(line[:78], frame)
        self.assertNotIn(line[:79], frame)
        ch.send("\x1bv")
        ch.expect_exact("Text editor vie")
        ch.send("w")
        ch.expect_exact("Text editor view on")
        self.assertIn(line[:119], ch.before)
        # A resize must rewrap, not alter the physical lines in the file.
        ch.setwinsize(25, 60)
        ch.expect_exact(line[:59])
        ch.setwinsize(25, 120)
        ch.expect_exact(line[:119])
        # Mouse positioning beyond the old 78-column limit, followed by
        # switching views, must retain the logical document position.
        ch.send("\x1b[<0;100;3M\x1b[<0;100;3m")
        ch.expect_exact("1:100")
        ch.send("\x1bv")
        ch.expect_exact("Text editor vie")
        ch.send("w")
        ch.expect_exact("Text editor view off")
        ch.send("X")
        save(ch)
        quit_editor(ch)
        self.assertEqual(p.read_bytes(), original[:99] + b"X" + original[99:])

    def test_text_editor_view_odt_is_view_only(self):
        line = "0123456789" * 24
        content = CONTENT.replace("<text:p text:style-name=\"Body\">Hello", "<text:p>" + line + "</text:p><text:p text:style-name=\"Body\">Hello", 1)
        fixture(self.p, content)
        original = self.p.read_bytes()
        ch = open_editor(self.p, dimensions=(25, 120), home=self.p.parent)
        frame = ch.before.rsplit("\x1b[?25l", 1)[-1]
        self.assertIn(line[:78], frame)
        self.assertNotIn(line[:79], frame)
        ch.send("\x1bv")
        ch.expect_exact("Text editor vie")
        self.assertNotIn("•", ch.before)
        ch.send("w")
        ch.expect_exact("Text editor view on")
        self.assertIn(line[:119], ch.before)
        # Quit without a save prompt: toggling the view isn't an edit.
        quit_editor(ch)
        self.assertEqual(self.p.read_bytes(), original)

    def test_text_editor_view_defaults_on_open(self):
        line = "0123456789" * 24
        fixture(self.p, CONTENT.replace("<text:p text:style-name=\"Body\">Hello",
            "<text:p>" + line + "</text:p><text:p text:style-name=\"Body\">Hello", 1))
        p = self.p.with_suffix(".txt")
        p.write_text(line + "\n")
        ch = open_editor(p, dimensions=(25, 120), home=p.parent)
        ch.send("\x1bf" + "o")
        ch.expect_exact("Open ODT / text:")
        ch.send(str(self.p) + "\r")
        ch.expect_exact("Opened ODT")
        frame = ch.before.rsplit("\x1b[?25l", 1)[-1]
        self.assertIn(line[:78], frame)
        self.assertNotIn(line[:79], frame)
        ch.send("\x1bf" + "o")
        ch.expect_exact("Open ODT / text:")
        ch.send(str(p) + "\r")
        ch.expect_exact("Opened text")
        self.assertIn(line[:119], ch.before.rsplit("\x1b[?25l", 1)[-1])
        quit_editor(ch)

    def test_plain_text_roundtrip_and_edit(self):
        p = self.p.with_name("notes.txt")
        raw = b"\xef\xbb\xbf  cafe\xc3\xa9 & <tag>\t  \r\n\r\nlast\r\n"
        p.write_bytes(raw)
        ch = open_editor(p)
        save(ch)
        self.assertEqual(p.read_bytes(), raw)
        ch.send("X")
        save(ch)
        quit_editor(ch)
        self.assertEqual(p.read_bytes(), raw[:3] + b"X" + raw[3:])
        self.assertEqual(subprocess.check_output([EXE,"--text",str(p)]),
                         p.read_bytes()[3:].replace(b"\r\n",b"\n"))

    def test_plain_text_variants_and_invalid_input(self):
        p=self.p.with_name("notes.txt")
        for raw in (b"",b"abc",b"abc\n",b"\n\n",b" \t  ",b"a\rb\r",b"\xef\xbb\xbf"):
            p.write_bytes(raw)
            ch=open_editor(p);save(ch);quit_editor(ch)
            self.assertEqual(p.read_bytes(),raw)
        for raw in (b"bad\x00text",b"bad\xff",b"a\r\nb\n"):
            p.write_bytes(raw)
            r=subprocess.run([EXE,"--text",str(p)],capture_output=True)
            self.assertNotEqual(r.returncode,0)
            self.assertEqual(p.read_bytes(),raw)

    def test_text_formatting_guard_and_odt_conversion(self):
        p=self.p.with_name("notes.txt");p.write_bytes(b"Hello")
        ch=open_editor(p)
        ch.sendcontrol("a");ch.send("\x1bb");ch.expect("Selection formatted")
        ch.sendcontrol("s");ch.expect(r"Save as ODT\?")
        ch.send("n\r");ch.expect("Save cancelled")
        self.assertEqual(p.read_bytes(),b"Hello")
        ch.sendcontrol("s");ch.expect(r"Save as ODT\?");ch.send("y\r")
        ch.expect("Save as:");ch.sendcontrol("u");ch.send("formatted.odt\r");ch.expect("Saved ")
        quit_editor(ch)
        q=p.with_name("formatted.odt")
        self.assertIn(b'fo:font-weight="bold"',xml(q))
        self.assertEqual(p.read_bytes(),b"Hello")
        self.assertEqual(subprocess.check_output([EXE,"--text",str(q)]),b"Hello\n")

    def test_odt_text_export_keeps_dirty_buffer(self):
        fixture(self.p);before=self.p.read_bytes()
        ch=open_editor(self.p);ch.send("X")
        ch.send("\x1bw");ch.expect("Save as:");ch.sendcontrol("u");ch.send("export.txt\r")
        ch.expect(r"Export\?");ch.send("n\r");ch.expect("Export cancelled")
        q=self.p.with_name("export.txt");self.assertFalse(q.exists())
        ch.send("\x1bw");ch.expect("Save as:");ch.sendcontrol("u");ch.send("export.txt\r")
        ch.expect(r"Export\?");ch.send("y\r");ch.expect("Exported text copy")
        self.assertIn(b"XHello",q.read_bytes());self.assertEqual(self.p.read_bytes(),before)
        ch.send("\x1bq");ch.expect(r"Save changes\?");ch.send("o");ch.expect(pexpect.EOF);ch.close()
        self.assertEqual(self.p.read_bytes(),before)

    def test_browser_text_and_external_change(self):
        fixture(self.p);p=self.p.with_name("notes.txt");p.write_bytes(b"Original")
        ch=open_editor(self.p);ch.sendcontrol("o");ch.expect("Open ODT / text:");ch.expect("notes.txt")
        ch.send("notes.txt\r");ch.expect("Opened text")
        ch.send("X");p.write_bytes(b"Externally replaced")
        ch.sendcontrol("s");ch.expect("Original changed on disk")
        ch.send("\x1bq");ch.expect(r"Save changes\?");ch.send("o");ch.expect(pexpect.EOF);ch.close()
        self.assertEqual(p.read_bytes(),b"Externally replaced")

    def test_new_text_and_undo_formatting(self):
        p=self.p.with_name("fresh.txt")
        ch=open_editor(p);ch.send("One\rTwo\r");save(ch)
        self.assertEqual(p.read_bytes(),b"One\nTwo\n")
        ch.sendcontrol("a");ch.send("\x1bb");ch.expect("Selection formatted")
        ch.sendcontrol("z");ch.expect("Undo");save(ch);quit_editor(ch)
        self.assertEqual(p.read_bytes(),b"One\nTwo\n")
        ch=pexpect.spawn(EXE,[],encoding="utf-8",timeout=6,cwd=str(self.p.parent),
                         dimensions=(25,80),env={**os.environ,"TERM":"xterm","LC_ALL":"C.UTF-8","ODDTEXT_CONFIG":"/dev/null"})
        ch.expect("New ODT document");ch.send("Untitled text");ch.sendcontrol("s");ch.expect("Save as:")
        ch.send("untitled.txt\r");ch.expect("Saved ");quit_editor(ch)
        self.assertEqual(p.with_name("untitled.txt").read_bytes(),b"Untitled text")
        self.assertNotEqual(subprocess.run([EXE,"--text",str(p.with_name("missing.txt"))],capture_output=True).returncode,0)

    def test_framed_table_mouse_jump(self):
        ch = open_editor(self.p)
        ch.send("\x1bg")
        ch.expect("Insert table")
        ch.sendcontrol("u")
        ch.send("2\t\x15"+"2\r")
        ch.expect("Structure updated")
        ch.send("\x1bg")
        ch.expect("Table navigator")
        ch.send("\x1b[<0;50;5M\x1b[<0;50;5m")
        ch.expect("cell 1,2")
        ch.send("\x1b[<0;50;5M\x1b[<0;50;5m")
        ch.expect("Cell 1,2")
        ch.send("Click")
        save(ch)
        quit_editor(ch)
        cells = ET.fromstring(xml(self.p)).findall(".//table:table-cell",NS)
        self.assertIn("Click", "".join(cells[1].itertext()))

if __name__ == "__main__":
    unittest.main(verbosity=2)
