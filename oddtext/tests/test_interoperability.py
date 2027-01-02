#!/usr/bin/env python3
"""Optional real Writer round-trip smoke tests. No runtime dependency.
Run make test-interop with soffice (LibreOffice) and pdftotext installed.
Each conversion uses an isolated profile and disposable documents.
"""
import pathlib
import shutil
import subprocess
import tempfile
import unittest
import zipfile
import xml.etree.ElementTree as ET

from test_oddtext import EXE, NS, TXT, STY, open_editor, save, quit_editor, xml
import test_oddtext as helpers

WRITER=shutil.which("soffice") or shutil.which("libreoffice")
PDFTEXT=shutil.which("pdftotext")


@unittest.skipUnless(WRITER and PDFTEXT,"requires LibreOffice and pdftotext")
class Interoperability(unittest.TestCase):
    def setUp(self):
        self.temp=tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.dir=pathlib.Path(self.temp.name)
        self.writer=self.dir/"writer";self.writer.mkdir()
        self.pdf=self.dir/"pdf";self.pdf.mkdir()
        self.profile=(self.dir/"profile").as_uri()

    def convert(self,source,extension,output):
        result=subprocess.run([WRITER,"-env:UserInstallation="+self.profile,"--headless",
            "--convert-to",extension,"--outdir",str(output),str(source)],
            text=True,capture_output=True,timeout=90)
        path=output/(source.stem+"."+extension)
        self.assertTrue(path.exists(),result.stdout+result.stderr)
        self.assertEqual(result.returncode,0,result.stderr)
        return path

    def pdf_text(self,source):
        return subprocess.check_output([PDFTEXT,"-layout",str(self.convert(source,"pdf",self.pdf)),"-"],text=True)

    def test_numbering_and_indexes_round_trip(self):
        p=self.dir/"report.odt"
        ch=open_editor(p,dimensions=(35,110))
        ch.send("Intro");save(ch);quit_editor(ch)
        with zipfile.ZipFile(p) as z:
            entries={n:z.read(n) for n in z.namelist()}
        prefix=entries["content.xml"].decode().split("<office:text>")[0]+"<office:text>"
        decl='<text:sequence-decls><text:sequence-decl text:name="Figure" text:display-outline-level="1" text:separation-character="."/></text:sequence-decls>'
        def caption(ref,n,description):
            return (f'<text:p>Figure<text:s/><text:sequence xmlns:ooow="http://openoffice.org/2004/writer" '
                f'text:name="Figure" text:ref-name="{ref}" style:num-format="1" '
                f'text:formula="ooow:Figure+1">{n}</text:sequence>: {description}</text:p>')
        body=decl+'<text:p>Intro</text:p><text:h text:outline-level="1"><text:bookmark text:name="ChapterA"/>First chapter</text:h>'+caption("fig1","1.1","Diagram")
        body+='<text:p>See <text:sequence-ref text:reference-format="value" text:ref-name="fig2">2.1</text:sequence-ref> in chapter <text:bookmark-ref text:reference-format="chapter" text:ref-name="ChapterA">1</text:bookmark-ref>.</text:p>'
        body+='<text:h text:outline-level="1">Second chapter</text:h>'+caption("fig2","2.1","Second diagram")
        entries["content.xml"]=(prefix+body+"</office:text></office:body></office:document-content>").encode()
        with zipfile.ZipFile(p,"w") as z:
            for n,b in entries.items(): z.writestr(n,b)
        ch=open_editor(p,dimensions=(35,110))
        ch.send("\x1bmo");ch.expect("Document numbering");ch.send("\r");ch.expect("Document numbering updated")
        ch.send("\x1bny");ch.expect("List of Figures inserted: 2 captions")
        ch.send("\x1bnc");ch.expect("Contents depth");ch.send("\r");ch.expect("Contents inserted: 2 headings")
        ch.send("\x1bno");ch.expect("Footer text");ch.send("Page \t"+"\x1b[C"*3+"\r");ch.expect("Footer updated")
        save(ch);quit_editor(ch)
        printed=self.pdf_text(p)
        self.assertIn("Figure 1.1: Diagram",printed)
        self.assertIn("Figure 2.1: Second diagram",printed)
        self.assertIn("See 2.1 in chapter 1.",printed)
        self.assertIn("Page 1 of 1",printed)
        q=self.convert(p,"odt",self.writer)
        root=ET.fromstring(xml(q))
        self.assertEqual(len(root.findall(".//text:sequence",NS)),2)
        targets={n.get(f"{{{TXT}}}ref-name") for n in root.findall(".//text:sequence",NS)}
        self.assertIn(root.find(".//text:sequence-ref",NS).get(f"{{{TXT}}}ref-name"),targets)
        projected=subprocess.check_output([EXE,"--text",str(q)],text=True)
        self.assertIn("1. First chapter",projected)
        self.assertIn("2. Second chapter",projected)
        self.assertIn("List of Figures",projected)
        ps=subprocess.check_output([EXE,"--postscript",str(q)])
        self.assertIn(b"(List of Figures) show",ps)

    def test_image_frame_columns_round_trip(self):
        p=self.dir/"layout.odt"
        image=self.dir/"image.png"; image.write_bytes(helpers.Oddtext.raster_png(8,4))
        ch=open_editor(p,dimensions=(35,110))
        ch.send("Column left\rColumn right")
        ch.sendcontrol("a");ch.send("\x1bmm");ch.expect("Section name");ch.send("\r")
        ch.expect("Section columns");ch.send("\r");ch.expect("Section columns updated")
        save(ch);quit_editor(ch)
        # Add a separate top-level paragraph without altering the native section.
        with zipfile.ZipFile(p) as z: entries={n:z.read(n) for n in z.namelist()}
        entries["content.xml"]=entries["content.xml"].replace(b"</office:text>",b"<text:p>Outside columns</text:p></office:text>")
        with zipfile.ZipFile(p,"w") as z:
            for n,b in entries.items(): z.writestr(n,b)
        ch=open_editor(p,dimensions=(35,110))
        ch.send("\x1b[1;5F");ch.send("\x1bnq");ch.expect("Insert text frame")
        ch.send("\t\tFrame body text\r");ch.expect("Text frame updated")
        # Move to the preceding ordinary paragraph, then insert a packaged image.
        ch.send("\x1b[1;5A");ch.send("\x1bnm");ch.expect("Insert PNG/JPEG file:")
        ch.send(str(image)+"\r");ch.expect("Image width");ch.sendcontrol("u");ch.send("2in\r");ch.expect("Structure updated")
        save(ch);quit_editor(ch)
        printed=self.pdf_text(p)
        for s in ("Column left","Column right","Outside columns","Frame body text"):
            self.assertIn(s,printed)
        q=self.convert(p,"odt",self.writer)
        root=ET.fromstring(xml(q))
        self.assertIsNotNone(root.find(".//text:section",NS))
        self.assertIsNotNone(root.find(".//draw:text-box",NS))
        self.assertIsNotNone(root.find(".//draw:image",NS))
        ps=subprocess.check_output([EXE,"--postscript",str(q)])
        import re
        coords={m[1].decode():float(m[0]) for m in re.findall(rb"([0-9.]+) [0-9.]+ moveto \((Column left|Column right)\) show",ps)}
        self.assertEqual(len(coords),2)
        self.assertGreater(coords["Column right"],coords["Column left"]+100)
        self.assertIn(b"(Frame body text) show",ps)
        with zipfile.ZipFile(q) as z:
            self.assertTrue(any(n.startswith("Pictures/") and len(z.read(n))>0 for n in z.namelist()))
        # Edit the Writer-normalized style/frame through Oddtext, then
        # verify Writer can render the re-saved document again.
        ch=open_editor(q,dimensions=(35,110))
        ch.send("\x1bmm");ch.expect("Section columns")
        ch.send("\r");ch.expect("Section columns updated")
        ch.send("\x1b[1;5F");ch.send("\x1bnq");ch.expect("Text frame properties")
        ch.send("\t\t");ch.sendcontrol("u");ch.send("Updated frame content\r");ch.expect("Text frame updated")
        save(ch);quit_editor(ch)
        printed=self.pdf_text(q)
        self.assertIn("Updated frame content",printed)
        self.assertIn("Column left",printed)

if __name__=="__main__":
    unittest.main(verbosity=2)
