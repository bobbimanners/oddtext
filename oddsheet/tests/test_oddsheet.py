#!/usr/bin/env python3
"""Native ODS, preservation, formula and terminal regression tests."""
import os
import re
import csv
import shutil
import pathlib
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET
import zipfile

EXE = pathlib.Path(__file__).resolve().parents[1] / 'oddsheet'
OFF = 'urn:oasis:names:tc:opendocument:xmlns:office:1.0'
TAB = 'urn:oasis:names:tc:opendocument:xmlns:table:1.0'
TXT = 'urn:oasis:names:tc:opendocument:xmlns:text:1.0'
OF = 'urn:oasis:names:tc:opendocument:xmlns:of:1.2'
MIME = b'application/vnd.oasis.opendocument.spreadsheet'
NS = {'office': OFF, 'table': TAB, 'text': TXT}

class Oddsheet(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.file = pathlib.Path(self.temp.name) / 'test.ods'
    def tearDown(self):
        self.temp.cleanup()
    def run_sheet(self, *args, ok=True):
        p = subprocess.run([str(EXE), str(self.file), *args], capture_output=True, text=True)
        self.assertEqual(p.returncode == 0, ok, p.stderr)
        return p
    def fixture(self, rows, signed=False):
        source = f'''<o:document-content xmlns:o="{OFF}" xmlns:t="{TAB}" xmlns:x="{TXT}" xmlns:of="{OF}" o:version="1.2"><o:body><o:spreadsheet><t:table t:name="Sheet1">{rows}</t:table></o:spreadsheet></o:body></o:document-content>'''
        with zipfile.ZipFile(self.file, 'w') as z:
            z.writestr('mimetype', MIME)
            z.writestr('content.xml', source)
            z.writestr('styles.xml', b'<styles/>')
            z.writestr('META-INF/manifest.xml', b'<manifest/>')
            z.writestr('opaque.bin', bytes(range(256)))
            if signed:
                z.writestr('META-INF/documentsignatures.xml', b'<signed/>')
        return source
    def xml(self):
        with zipfile.ZipFile(self.file) as z:
            return z.read('content.xml')
    def test_validation_list_persistence(self):
        self.run_sheet('--set','A1','Active','--validation-list','A1:B2','3',
                       'Active','Closed','A "quote"; & more','--save')
        root = ET.fromstring(self.xml())
        rule = root.find('.//table:content-validation', NS)
        name = rule.get('{'+TAB+'}name')
        self.assertEqual(rule.get('{'+TAB+'}condition'),
                         'of:cell-content-is-in-list("Active";"Closed";"A ""quote""; & more")')
        self.assertEqual(len([c for c in root.findall('.//table:table-cell', NS)
                              if c.get('{'+TAB+'}content-validation-name') == name]), 4)
        self.run_sheet('--set','A1','Closed','--save')
        self.assertEqual(self.run_sheet('--get','A1').stdout.strip(), 'Closed')
        self.assertIn(name.encode(), self.xml())
        before = self.xml()
        self.run_sheet('--validation-list','A1:A3','1','Other','--save',ok=False)
        self.assertEqual(before, self.xml())

    def test_named_database_ranges(self):
        self.run_sheet('--set','A1','Header','--set','B3','Value',
                       '--define-database','Tasks','A1:B3','header','--save')
        root = ET.fromstring(self.xml())
        db = root.find('.//table:database-range', NS)
        self.assertEqual(db.get('{'+TAB+'}name'), 'Tasks')
        self.assertEqual(db.get('{'+TAB+'}contains-header'), 'true')
        self.assertTrue(db.get('{'+TAB+'}target-range-address').endswith('.B3'))
        self.run_sheet('--define-database','Tasks','A1:A2','header',ok=False)
        self.run_sheet('--define-database','Other','C1:D2','noheader','--save')
        self.assertEqual(len(ET.fromstring(self.xml()).findall('.//table:database-range', NS)), 2)

    def test_named_native_filter_lifecycle(self):
        self.run_sheet('--set','A1','Header','--set','A2','2','--set','A3','5',
                       '--define-database','Tasks','A1:A3','header',
                       '--define-database','Other','B1:B3','header','--save')
        self.run_sheet('--native-filter','A1:A3','1','>','number','3','header','--save')
        self.assertIn(b'visibility="filter"', self.xml())
        self.run_sheet('--set','A2','7','--reapply-native-filter','--save')
        self.assertNotIn(b'visibility="filter"', self.xml())
        ranges = ET.fromstring(self.xml()).findall('.//table:database-range', NS)
        self.assertEqual([r.get('{'+TAB+'}name') for r in ranges], ['Tasks','Other'])
        self.assertIsNotNone(ranges[0].find('table:filter', NS))
        self.run_sheet('--clear-native-filter','--save')
        ranges = ET.fromstring(self.xml()).findall('.//table:database-range', NS)
        self.assertEqual(len(ranges), 2)
        self.assertIsNone(ranges[0].find('table:filter', NS))

    def test_native_compound_lifecycle(self):
        self.run_sheet('--set','A1','Status','--set','B1','Priority',
                       '--set','A2','Active','--set','B2','5',
                       '--set','A3','Active','--set','B3','1',
                       '--set','A4','Closed','--set','B4','5',
                       '--define-database','Tasks','A1:B4','header','--save')
        def hidden():
            rows = ET.fromstring(self.xml()).findall('.//table:table-row',NS)
            return [i+1 for i,r in enumerate(rows) if r.get('{'+TAB+'}visibility') == 'filter']
        for mode, expected in [('and',[3,4]),('or',[])]:
            self.run_sheet('--native-multi','A1:B4',mode,'header','2',
                           '1','=','text','Active','2','>','number','2','--save')
            root = ET.fromstring(self.xml())
            self.assertEqual(len(root.findall('.//table:filter-'+mode+'/table:filter-condition',NS)),2)
            self.assertEqual(hidden(),expected)
            self.run_sheet('--set','B3','5','--reapply-native-filter','--save')
            self.assertEqual(hidden(),[4] if mode == 'and' else [])
            self.run_sheet('--clear-native-filter','--set','B3','1','--save')
            self.assertEqual(hidden(),[])
            db = ET.fromstring(self.xml()).find('.//table:database-range',NS)
            self.assertEqual(db.get('{'+TAB+'}name'),'Tasks')
            self.assertIsNone(db.find('table:filter',NS))
        before = self.xml()
        self.run_sheet('--native-multi','A1:B4','and','header','2',
                       '1','=','text','Active','3','>','number','2','--save',ok=False)
        self.assertEqual(self.xml(),before)

    def test_pl9_appearance_and_sister_app_consistency(self):
        import pexpect
        rc=pathlib.Path(self.temp.name)/'appearance.rc'
        rc.write_text('theme = classic\nborders = ascii\nmouse = on\nautosave = 0\n')
        env={**os.environ,'HOME':self.temp.name,'TERM':'xterm','LC_ALL':'C.UTF-8',
             'ODDSHEET_CONFIG':str(rc),'ODDTEXT_CONFIG':str(rc)}
        self.run_sheet('--set','A1','SHEET_CONTENT','--save')
        marker=b'\x1b[2J\x1b[H\x1b[?25l'
        def drain(ch):
            out=b''
            while True:
                try: out+=ch.read_nonblocking(65536,timeout=.18)
                except pexpect.TIMEOUT: return out
        def exercise(exe,args):
            ch=pexpect.spawn(str(exe),args,encoding=None,timeout=5,dimensions=(24,80),env=env)
            try:
                drain(ch)
                ch.send(b'\x1bot')
                first=drain(ch)
                start=first.index(marker)
                first=first[start:]
                self.assertIn(b'Colour theme (live preview)',first)
                self.assertIn(b'Classic - white on blue, cyan menus',first)
                self.assertIn(b'Preview',first)
                self.assertNotIn(b'SHEET_CONTENT',first)
                # Mouse selects Amber at row 6, without accepting.
                ch.send(b'\x1b[<0;4;6M')
                preview=drain(ch)
                self.assertIn(b'\x1b[0;33;40m',preview)
                ch.send(b'\x1b')
                cancelled=drain(ch)
                self.assertIn(b'\x1b[0;37;44m',cancelled)
                ch.send(b'\x1bot'); drain(ch)
                ch.send(b'\x1b[B\r'); applied=drain(ch)
                self.assertIn(b'Theme: terminal',applied)
                # Resize while choosing borders; select Unicode then ASCII.
                ch.send(b'\x1bol'); initial=drain(ch)
                self.assertIn(b'Line drawing (live preview)',initial)
                self.assertIn(b'+- Preview ',initial)
                ch.send(b'\x1b[A'); changed=drain(ch)
                self.assertIn('┌'.encode(),changed)
                self.assertNotIn(marker,changed)
                self.assertNotIn(b'SHEET_CONTENT',changed)
                ch.setwinsize(12,40); resized=drain(ch)
                self.assertIn(marker,resized)
                self.assertIn(b'Preview',resized)
                ch.send(b'\r')
                self.assertIn(b'Line drawing: unicode',drain(ch))
                ch.send('\x1bq'); ch.expect(pexpect.EOF)
                return first
            finally: ch.close(force=True)
        sheet=exercise(EXE,[str(self.file)])
        sibling=EXE.parent.parent/'oddtext'/'oddtext'
        if sibling.exists():
            word=exercise(sibling,[])
            self.assertEqual(sheet,word)

    def test_pl9_effective_preferences_and_aliases(self):
        rc=pathlib.Path(self.temp.name)/'rc'; rc.write_text('theme = white\nautosave = 12\n'
                     'bind.new = F3\nbind.pdf = Alt-1\nbind.properties = Alt-2\nbind.save = F9\n')
        env={**os.environ,'ODDSHEET_CONFIG':str(rc)}
        effective=subprocess.check_output([str(EXE),'--keybindings'],text=True,env=env)
        self.assertIn('theme = light\n',effective)
        self.assertIn('autosave = 12\n',effective)
        self.assertIn('bind.new-workbook = F3\n',effective)
        self.assertIn('bind.export-pdf = Alt-1\n',effective)
        self.assertIn('bind.properties = Alt-2\n',effective)
        self.assertIn('bind.save = F9\n',effective)
        self.assertIn('bind.find = Ctrl-F\n',effective)
        rc.write_text(effective)
        self.assertEqual(subprocess.check_output([str(EXE),'--keybindings'],text=True,env=env),effective)
        defaults=subprocess.check_output([str(EXE),'--default-config'],text=True,env=env)
        self.assertIn('theme = classic\n',defaults)
        self.assertIn('bind.properties = Alt-P, F11\n',defaults)

    def test_pl8_additional_functions(self):
        args=['--set','A1','2','--set','A2','4','--set','A3','6','--set','A4','4',
              '--set','B1','5','--set','B2','9','--set','B3','13','--set','B4','9',
              '--set','C1','-100','--set','C2','60','--set','C3','60','--set','D1','2027-01-01']
        cases=[
            ('ROW()',1),('COLUMN()',5),('ROWS(A1:A4)',4),('COLUMNS(A1:B4)',2),
            ('CHOOSE(2;1/0;42;1/0)',42),('NA()','#N/A'),('ISERROR(1/0)',1),
            ('ISERR(NA())',0),('ISNA(NA())',1),('ERROR.TYPE(1/0)',2),('XOR(1;0;1)',0),
            ('CEILING(2.3;1)',3),('FLOOR(2.3;1)',2),('CEILING(-2.3;-1)',-2),('FLOOR(-2.3;-1)',-3),('CEILING(-2.3;-1;1)',-3),('FLOOR(-2.3;-1;1)',-2),('MROUND(2.5;1)',3),
            ('FACTDOUBLE(7)',105),('COMBINA(4;3)',20),('PERMUTATIONA(4;3)',64),
            ('COT(1)',0.642092615934),('ACOT(1)',0.785398163397),('SEC(1)',1.85081571768),
            ('CSC(1)',1.18839510578),('QUARTILE(A1:A4;1)',3.5),('RANK(4;A1:A4)',2),
            ('GEOMEAN(A1:A3)',3.63424118566),('HARMEAN(A1:A3)',3.27272727273),
            ('AVEDEV(A1:A3)',4/3),('DEVSQ(A1:A3)',8),('MODE(A1:A4)',4),
            ('CORREL(B1:B4;A1:A4)',1),('COVAR(B1:B4;A1:A4)',4),('SLOPE(B1:B4;A1:A4)',2),
            ('INTERCEPT(B1:B4;A1:A4)',1),('RSQ(B1:B4;A1:A4)',1),('FORECAST(10;B1:B4;A1:A4)',21),
            ('IRR(C1:C3)',0.130662386292),('SLN(100;10;3)',30),('SYD(100;10;3;1)',45),
            ('EFFECT(.12;12)',0.126825030132),('NOMINAL(.126825030132;12)',.12),
            ('NETWORKDAYS(DATE(2026;12;28);DATE(2027;1;3);D1)',4),
            ('WORKDAY(DATE(2026;12;28);4;D1)=DATE(2027;1;4)',1),
            ('CLEAN("abc"&CHAR(9)&"def")','abcdef'),('PROPER("hello WORLD")','Hello World'),
            ('UNICHAR(937)','Ω'),('UNICODE("Ω")',937),
            ('IF(1;5)',5),('IF(0;5)',0),('SUBTOTAL(9;A1:A4)',16),
            ('ISERROR(UNKNOWN())','~#UNSUPPORTED'),('IRR(A1:A3)','#NUM!'),
            ('MODE(A1:A3)','#N/A'),('ROWS(A1:A1048576)',1048576)]
        for i,(f,_) in enumerate(cases,1): args+=['--set',f'E{i}','='+f,'--get',f'E{i}']
        result=self.run_sheet(*args,'--save').stdout.splitlines()
        self.assertEqual(len(result),len(cases))
        for (f,expected),actual in zip(cases,result):
            if isinstance(expected,str): self.assertEqual(actual,expected,f)
            else: self.assertAlmostEqual(float(actual),expected,places=8,msg=f)

    def test_pl8_boolean_caches(self):
        self.run_sheet('--set','A1','3','--set','B1','=A1>2','--set','B2','=ISLOGICAL(B1)','--save')
        cells=ET.fromstring(self.xml()).findall('.//table:table-cell',NS)
        logical=[c for c in cells if c.get(f'{{{TAB}}}formula')]
        self.assertEqual([c.get(f'{{{OFF}}}value-type') for c in logical],['boolean','boolean'])
        self.assertEqual([c.get(f'{{{OFF}}}boolean-value') for c in logical],['true','true'])
        self.run_sheet('--set','A1','1','--save')
        self.assertEqual(self.run_sheet('--get','B1','--get','B2').stdout.splitlines(),['0','1'])
        self.assertIn(b'osoffice:boolean-value="false"',self.xml())
        self.run_sheet('--set','B1','=10','--save')
        self.assertEqual(self.run_sheet('--get','B2').stdout.strip(),'0')

    def test_pl8_known_error_caches(self):
        self.run_sheet('--set','A1','2','--set','B1','=10/A1','--save')
        self.run_sheet('--set','A1','0','--save')
        self.assertEqual(self.run_sheet('--get','B1').stdout.strip(),'#DIV/0!')
        self.assertIn(b'oscalc:value-type="error"',self.xml())
        self.run_sheet('--set','A1','5','--save')
        self.assertEqual(self.run_sheet('--get','B1').stdout.strip(),'2')
        self.assertNotIn(b'oscalc:value-type="error"',self.xml())

    def test_pl8_subtotal_native_filter(self):
        self.run_sheet('--set','A1','Name','--set','B1','Value','--set','A2','Apple','--set','B2','2',
                       '--set','A3','Pear','--set','B3','3','--set','A4','Apple','--set','B4','5',
                       '--set','B5','=SUBTOTAL(9;B2:B4)','--set','B6','=SUBTOTAL(9;B2:B5)','--save')
        self.assertEqual(self.run_sheet('--get','B5','--get','B6').stdout.splitlines(),['10','10'])
        self.run_sheet('--native-filter','A1:B4','1','=','text','Apple','header','--save')
        self.assertEqual(self.run_sheet('--get','B5','--get','B6').stdout.splitlines(),['7','7'])
        self.run_sheet('--clear-native-filter','--save')
        self.assertEqual(self.run_sheet('--get','B5','--get','B6').stdout.splitlines(),['10','10'])

    def test_pl7_csv_export_and_pdf(self):
        out=pathlib.Path(self.temp.name)/'report.csv'
        self.run_sheet('--set','A1',"'001",'--set','B1','a,"b"','--set','C1','=2+3','--set','A2','first\nsecond','--save')
        self.run_sheet('--export-csv',str(out),'comma','auto')
        with out.open(newline='') as f:
            self.assertEqual(list(csv.reader(f)),[['001','a,"b"','5'],['first\nsecond','','']])
        before=out.read_bytes()
        self.run_sheet('--export-csv',str(out),'comma','auto',ok=False)
        self.assertEqual(before,out.read_bytes())
        if shutil.which('ps2pdf'):
            pdf=out.with_suffix('.pdf')
            self.run_sheet('--export-pdf',str(pdf),'auto','native')
            self.assertTrue(pdf.read_bytes().startswith(b'%PDF-'))
            self.run_sheet('--export-pdf',str(pdf),'auto','native',ok=False)

    def test_pl7_move_references_and_atomic_refusal(self):
        self.run_sheet('--set','A1','2','--set','B1','=A1*3','--set','C1','=SUM(A1:B1)','--set','D1','=$A$1','--format','A1','bold',
                       '--add-sheet','Other','--sheet','Other','--set','A1','=[Sheet1.A1]+1','--sheet','Sheet1','--save')
        before=self.file.read_bytes()
        self.run_sheet('--move-range','A1','A3','--save',ok=False) # partially intersects SUM range
        self.assertEqual(before,self.file.read_bytes())
        self.run_sheet('--move-range','A1:B1','A3','--save')
        self.assertEqual(self.run_sheet('--get','A1','--get','A3','--get','B3','--get','C1','--get','D1','--sheet','Other','--get','A1').stdout.splitlines(),['','2','6','8','2','3'])
        self.assertIn(b'[.$A$3]',self.xml())
        self.assertIn(b'[Sheet1.A3]',self.xml())

    def test_pl7_sparse_clear_and_direct_formatting(self):
        self.run_sheet('--new-style','Named','-','--set','A1','hello','--format','A1','style=Named','--format','A1','underline','--set','A500000','keep','--save')
        self.assertIn(b'text-underline-style="solid"',self.xml())
        self.run_sheet('--format','A1','clear-direct','--clear','A1:A499999','--save')
        self.assertEqual(self.run_sheet('--get','A1','--get','A500000').stdout.splitlines(),['','keep'])
        root=ET.fromstring(self.xml())
        first=root.find('.//table:table-row/table:table-cell',NS)
        self.assertEqual(first.get('{'+TAB+'}style-name'),'Named')
        self.assertLess(len(self.xml()),20000)

    def test_pl7_multi_run_rich(self):
        self.run_sheet('--set','A1','Hello world','--rich-format','A1','1','5','bold','--rich-format','A1','3','7','italic','--save')
        self.assertEqual(self.run_sheet('--get','A1').stdout.strip(),'Hello world')
        self.assertIn(b'font-weight="bold"',self.xml())
        self.assertIn(b'font-style="italic"',self.xml())
        self.assertIn('llo',self.run_sheet('--rich-runs','A1').stdout)
        ps=pathlib.Path(self.temp.name)/'rich.ps'
        self.run_sheet('--print-ps',str(ps),'auto','native')
        self.assertIn(b'(He) show',ps.read_bytes())
        self.assertIn(b'(llo) show',ps.read_bytes())

    def test_pl11_span_font_colour_and_size(self):
        self.run_sheet('--set','A1','Hello world','--rich-format','A1','1','5','font=Helvetica',
                       '--rich-format','A1','2','3','size=14pt','--rich-format','A1','3','2','fg=#123456','--save')
        self.assertEqual(self.run_sheet('--get','A1').stdout.strip(),'Hello world')
        self.assertIn(b'font-family="Helvetica"',self.xml())
        self.assertIn(b'font-size="14pt"',self.xml())
        self.assertIn(b'color="#123456"',self.xml())
        before=self.file.read_bytes()
        self.run_sheet('--rich-format','A1','1','5','bg=#000000','--save',ok=False)
        self.assertEqual(before,self.file.read_bytes())

    def test_pl7_reapply_native(self):
        self.run_sheet('--set','A1','Header','--set','A2','2','--set','A3','5','--native-filter','A1:A3','1','>','number','3','header','--save')
        self.assertIn(b'visibility="filter"',self.xml())
        self.run_sheet('--set','A2','7','--reapply-native-filter','--save')
        self.assertNotIn(b'visibility="filter"',self.xml())
        self.assertIn(b'filter-condition',self.xml())

    def test_pl7_cut_undo_and_picker(self):
        import pexpect
        self.run_sheet('--set','A1','2','--set','B1','=A1*3','--save')
        env={**os.environ,'HOME':self.temp.name,'TERM':'linux'}
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env=env)
        try:
            ch.expect('Sheet 1/1'); ch.sendcontrol('x'); ch.expect('Cut pending:')
            ch.send('\x1b[B'); ch.sendcontrol('v'); ch.expect('Cells moved')
            ch.sendcontrol('z'); ch.expect('Sheet 1/1')
            ch.sendcontrol('y'); ch.expect('Sheet 1/1')
            ch.sendcontrol('s'); ch.expect('Saved')
            ch.sendcontrol('o'); ch.expect('Open ODS workbook:'); ch.expect('test.ods')
            ch.send('\t\x1b[B\r'); ch.expect('Workbook opened')
            ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(self.run_sheet('--get','A1','--get','A2','--get','B1').stdout.splitlines(),['','2','6'])

    def test_pl7_filter_checklist(self):
        import pexpect
        self.run_sheet('--set','A1','Name','--set','A2','Apple','--set','A3','Pear','--set','A4','Apple','--save')
        env={**os.environ,'HOME':self.temp.name,'TERM':'linux'}
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env=env)
        try:
            ch.expect('Sheet 1/1'); ch.send('\x1bv'+'v'); ch.expect('First row is header')
            ch.send('\r'); ch.expect('Filter by values'); ch.expect('Apple'); ch.expect('Pear')
            ch.send('n \r'); ch.expect('Filter: 2 matching rows')
            ch.send('\x1b[B'); ch.expect('A2'); ch.send('\x1b[B'); ch.expect('A4')
            ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_pl6_csv_import_atomic(self):
        path=pathlib.Path(self.temp.name)/'data.csv'
        path.write_text('Name,ID,Value,Quoted,Formula\n"a,b",001,2.5,"23",=1+2\n"two\nlines",002,3,"a""b",\n',encoding='utf-8')
        self.run_sheet('--import-csv',str(path),'comma','Data','--save')
        p=self.run_sheet('--sheet','Data','--get','A2','--get','B2','--get','C2','--get','D2','--get','E2','--get','D3')
        self.assertEqual(p.stdout.splitlines(),['a,b','001','2.5','23','=1+2','a"b'])
        self.assertNotIn(b'table:formula=',self.xml())
        before=self.file.read_bytes()
        path.write_text('"unterminated')
        self.run_sheet('--import-csv',str(path),'comma','Broken','--save',ok=False)
        self.assertEqual(before,self.file.read_bytes())

    def test_pl6_native_page_and_filter(self):
        ps=pathlib.Path(self.temp.name)/'out.ps'
        self.run_sheet('--set','A1','Header','--set','A2','10','--set','A3','20',
                       '--page-setup','A1:A3','a4','landscape','0.5in','90','grid,headings',
                       '--native-filter','A1:A3','1','>','number','15','header','--save')
        self.assertIn(b'visibility="filter"',self.xml())
        self.assertIn(b'filter-condition',self.xml())
        self.run_sheet('--print-ps',str(ps),'auto','native')
        self.assertIn(b'%%BoundingBox: 0 0 842 596',ps.read_bytes())
        self.run_sheet('--clear-native-filter','--save')
        self.assertNotIn(b'visibility="filter"',self.xml())
        self.assertNotIn(b'filter-condition',self.xml())

    def test_pl6_rich_text(self):
        self.run_sheet('--set','A1','Hello world','--rich-format','A1','1','5','bold','--save')
        self.assertIn(b'span',self.xml())
        self.assertIn('Hello',self.run_sheet('--rich-runs','A1').stdout)
        self.run_sheet('--rich-set','A1','1','Greetings','--save')
        self.assertEqual(self.run_sheet('--get','A1').stdout.strip(),'Greetings world')
        self.assertIn(b'span',self.xml())

    def test_pl6_save_as_and_help_open(self):
        import pexpect
        self.run_sheet('--set','A1','ORIGINAL','--save')
        dest=pathlib.Path(self.temp.name)/'copy.ods'
        before=self.file.read_bytes()
        self.run_sheet('--save-as',str(dest))
        self.assertEqual(before,self.file.read_bytes())
        self.run_sheet('--save-as',str(dest),ok=False)
        env={**os.environ,'HOME':self.temp.name,'TERM':'linux'}
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env=env)
        try:
            ch.expect_exact('Sheet 1/1'); ch.send('\x1bOP'); ch.expect_exact('Using Oddsheet'); ch.send('\r')
            ch.expect_exact('Sheet 1/1'); ch.send('\x1bha'); ch.expect_exact('About Oddsheet')
            ch.expect_exact("Won't be big and professional like GNU"); ch.expect_exact('Bobbi + GPT6.2'); ch.send('\r')
            ch.expect_exact('Sheet 1/1'); ch.send('\x1bhk'); ch.expect_exact('Current key bindings'); ch.send('\r')
            ch.expect_exact('Sheet 1/1'); ch.sendcontrol('o'); ch.expect_exact('Open ODS workbook:'); ch.send(str(dest)+'\r')
            ch.expect_exact('Workbook opened'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_pl5_sort_formulas(self):
        self.run_sheet('--set','A1','3','--set','A2','1','--set','A3','2',
                       '--set','B1','=A1*2+$D$1','--set','B2','=A2*2+$D$1',
                       '--set','B3','=A3*2+$D$1','--set','D1','10','--set','E1','=A1',
                       '--sort','A1:B3','2','asc','noheader','--save')
        self.assertEqual(self.run_sheet('--get','A1','--get','B1','--get','B2','--get','B3','--get','E1').stdout.splitlines(),['1','12','14','16','1'])
        root=ET.fromstring(self.xml())
        rows=list(root.iter('{'+TAB+'}table-row'))
        self.assertIn('[.A1]',rows[0][1].get('{'+TAB+'}formula'))
        self.assertIn('[.$D$1]',rows[0][1].get('{'+TAB+'}formula'))
        self.assertIn('[.A3]',rows[2][1].get('{'+TAB+'}formula'))
        # An out-of-bounds relative shift must not install a partial sort.
        self.run_sheet('--set','A1','3','--set','A2','1','--set','B2','=A1','--save')
        before=self.file.read_bytes()
        self.run_sheet('--sort','A1:B2','1','asc','noheader','--save',ok=False)
        self.assertEqual(before,self.file.read_bytes())

    def test_pl5_regex_and_database_statistics(self):
        self.run_sheet('--set','A1','Item','--set','B1','Price','--set','A2','Apple','--set','B2','2','--set','A3','Apricot','--set','B3','4','--set','A4','Pear','--set','B4','8','--set','D1','Item','--set','D2','Ap.*','--save')
        with zipfile.ZipFile(self.file) as z: members={n:z.read(n) for n in z.namelist()}
        members['content.xml']=members['content.xml'].replace(b'<office:spreadsheet>',b'<office:spreadsheet><table:calculation-settings table:use-wildcards="false" table:use-regular-expressions="true"/>')
        with zipfile.ZipFile(self.file,'w') as z:
            for n,v in members.items(): z.writestr(n,v)
        formulas=['=COUNTIF(A2:A4;"Ap.*")','=MATCH("Ap.*";A2:A4;0)','=COUNTIF(A2:A4;"p")','=DVAR(A1:B4;2;D1:D2)','=DVARP(A1:B4;2;D1:D2)','=DSTDEVP(A1:B4;2;D1:D2)','=DSTDEV(A1:B4;2;D1:D2)','=COUNTIF(A2:A4;"[")']
        args=[]
        for i,f in enumerate(formulas,1): args+=['--set',f'E{i}',f,'--get',f'E{i}']
        vals=self.run_sheet(*args).stdout.splitlines()
        self.assertEqual(vals[:6],['2','1','0','2','1','1'])
        self.assertAlmostEqual(float(vals[6]),2**.5)
        self.assertEqual(vals[7],'#VALUE!')

    def test_pl6_menu_incremental_output(self):
        import pexpect
        self.run_sheet('--set','A1','DATA','--save')
        env={**os.environ,'HOME':self.temp.name,'TERM':'linux'}
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding=None,timeout=5,dimensions=(24,80),env=env)
        def drain():
            out=b''
            while True:
                try: out+=ch.read_nonblocking(65536,timeout=.2)
                except pexpect.TIMEOUT: return out
        try:
            initial=drain(); self.assertIn(b'Oddsheet 0.9pl16',initial)
            ch.send(b'\x1bf'); opening=drain(); self.assertIn(b'Save',re.sub(rb'\x1b\[[0-9;]*m',b'',opening))
            self.assertNotIn(b'DATA',opening); self.assertNotIn(b'\x1b[1;1H',opening)
            ch.send(b'\x1b[B'); down=drain(); plain=re.sub(rb'\x1b\[[0-9;]*m',b'',down); self.assertIn(b'New',plain)
            self.assertIn(b'Open...',plain)
            self.assertNotIn(b'Quit',down); self.assertNotIn(b'\x1b[1;1H',down)
            self.assertLess(len(down),len(opening))
            ch.send(b'\x1b'); self.assertIn(b'DATA',drain())
            ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_pl5_quick_filter_persistence(self):
        import pexpect
        self.run_sheet('--set','A1','Header','--set','A2','Apple','--set','A3','Pear','--set','A4','Apple','--save')
        rc=pathlib.Path(self.temp.name)/'rc'; rc.write_text('bind.quick-filter = F7\nbind.clear-filter = F8\nbind.go-to = Ctrl-G\n')
        env={**os.environ,'HOME':self.temp.name,'TERM':'xterm','ODDSHEET_CONFIG':str(rc)}
        def launch(): return pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env=env)
        before=self.file.read_bytes()
        ch=launch()
        try:
            ch.expect('Sheet 1/1'); ch.send('\x1b[B'); ch.expect('A2'); ch.send('\x1b[18~'); ch.expect('Quick filter: 2 matching rows'); ch.send('\x1b[B'); ch.expect('A4'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(before,self.file.read_bytes())
        ch=launch()
        try:
            ch.expect_exact('[filtered]'); ch.send('\x1b[A'); ch.expect('A2'); ch.send('\x1b[19~'); ch.expect('Filter cleared'); ch.send('\x1b[B'); ch.expect('A3'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        # A replacement of the ODS invalidates an old filter snapshot.
        ch=launch()
        try:
            ch.expect('Sheet 1/1'); ch.send('\x1b[A'); ch.expect('A2'); ch.send('\x1b[18~'); ch.expect('Quick filter: 2 matching rows'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.run_sheet('--set','A3','Apple','--save')
        ch=launch()
        try:
            ch.expect('Sheet 1/1'); ch.send('\x1b[B'); ch.expect('A3'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_pl5_untitled_save(self):
        import pexpect
        env={**os.environ,'HOME':self.temp.name,'TERM':'xterm'}
        ch=pexpect.spawn(str(EXE),[],encoding='utf-8',timeout=5,dimensions=(24,100),env=env,cwd=self.temp.name)
        try:
            ch.expect('Untitled'); ch.send('42\r'); ch.expect('42'); ch.sendcontrol('s')
            ch.expect('Save workbook as:'); ch.sendcontrol('u'); ch.send(str(self.file)+'\r')
            ch.expect('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(self.run_sheet('--get','A1').stdout.strip(),'42')
        before=self.file.read_bytes()
        ch=pexpect.spawn(str(EXE),[],encoding='utf-8',timeout=5,dimensions=(24,100),env=env,cwd=self.temp.name)
        try:
            ch.expect('Untitled'); ch.send('99\r'); ch.expect('99'); ch.send('\x1bq'); ch.expect('Unsaved changes'); ch.send('s'); ch.expect('Save workbook as:'); ch.sendcontrol('u'); ch.send(str(self.file)+'\r')
            ch.expect('Destination already exists'); ch.send('\x1b'); ch.expect('Save cancelled'); ch.send('\x1bq'); ch.expect('Unsaved changes'); ch.send('o'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(before,self.file.read_bytes())

    def test_pl3_functions(self):
        formulas=['=DAY(EDATE(DATE(2024;1;31);1))','=DAY(EOMONTH(DATE(2025;1;1);1))','=DATEVALUE("2026-01-01")-DATE(2026;1;1)','=TIMEVALUE("12:30")*48','=GCD(12;18;24)','=LCM(4;6)','=EVEN(-3)','=ODD(2)','=ISODD(3)','=ISEVEN(4)','=CODE(CHAR(65))','=REPLACE("abcdef";2;3;"X")','=SUMPRODUCT(A1:A3;A1:A3)','=MINIFS(A1:A3;A1:A3;">2")','=MAXIFS(A1:A3;A1:A3;"<5")','=ATAN2(1;1)*4/PI()']
        args=['--set','A1','2','--set','A2','4','--set','A3','6']
        for i,f in enumerate(formulas,1): args+=['--set',f'B{i}',f,'--get',f'B{i}']
        vals=self.run_sheet(*args,'--save').stdout.splitlines()
        self.assertEqual(vals[:8],['29','28','0','25','6','12','-4','3'])
        self.assertEqual(vals[10:],['65','aXef','56','4','4','1'])
    def test_pl3_wildcard(self):
        self.run_sheet('--set','A1','Apple','--set','A2','Apricot','--set','A3','A*','--set','A4','Pear','--save')
        with zipfile.ZipFile(self.file) as z: members={n:z.read(n) for n in z.namelist()}
        members['content.xml']=members['content.xml'].replace(b'<office:spreadsheet>',b'<office:spreadsheet><table:calculation-settings table:use-wildcards="true" table:use-regular-expressions="false"/>')
        with zipfile.ZipFile(self.file,'w') as z:
            for n,v in members.items(): z.writestr(n,v)
        self.assertEqual(self.run_sheet('--set','B1','=COUNTIF(A1:A4;"A*")','--get','B1','--set','B2','=MATCH("A~*";A1:A4;0)','--get','B2','--set','B3','=COUNTIF(A1:A4;"<>A*")','--get','B3').stdout.splitlines(),['3','3','1'])
    def test_pl3_multi_filter(self):
        import pexpect
        self.run_sheet('--set','A1','Key','--set','B1','Name','--set','A2','8','--set','B2','Apple','--set','A3','9','--set','B3','Pear','--set','A4','3','--set','B4','Apple','--save')
        rc=pathlib.Path(self.temp.name)/'rc'; rc.write_text('bind.filter = F7\n')
        env={**os.environ,'HOME':self.temp.name,'TERM':'xterm','ODDSHEET_CONFIG':str(rc)}
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env=env)
        try:
            ch.expect('Oddsheet 0.9'); ch.sendcontrol('k'); ch.send('\x1b[B'*3+'\x1b[C'); ch.expect('B4'); ch.send('\x1b[18~'); ch.expect('Filter key column'); ch.send('\r'); ch.expect('Filter comparison'); ch.send('\x1b[B'*4+'\r'); ch.expect('Compare with value:'); ch.send('5\r'); ch.expect('Filter criteria'); ch.send('\x1b[B\r'); ch.expect('Filter key column'); ch.send('\x1b[B\r'); ch.expect('Filter comparison'); ch.send('\r'); ch.expect('Compare with value:'); ch.send('Apple\r'); ch.expect('Filter criteria'); ch.send('\r'); ch.expect('Combine criteria'); ch.send('\r'); ch.expect('First row contains headings'); ch.send('\r'); ch.expect('Filter: 1 matching rows'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_pl3_sort_times_booleans(self):
        self.fixture('<t:table-row><t:table-cell o:value-type="time" o:time-value="PT12H"><x:p>12:00</x:p></t:table-cell><t:table-cell o:value-type="boolean" o:boolean-value="true"><x:p>TRUE</x:p></t:table-cell></t:table-row><t:table-row><t:table-cell o:value-type="time" o:time-value="PT1H"><x:p>01:00</x:p></t:table-cell><t:table-cell o:value-type="boolean" o:boolean-value="false"><x:p>FALSE</x:p></t:table-cell></t:table-row>')
        self.run_sheet('--sort','A1:B2','1','asc','noheader','--save')
        rows=list(ET.fromstring(self.xml()).iter('{'+TAB+'}table-row'))
        self.assertEqual(rows[0][0].get('{'+OFF+'}time-value'),'PT1H')
        self.assertEqual(rows[0][1].get('{'+OFF+'}boolean-value'),'false')

    def test_worksheet_management_and_references(self):
        self.run_sheet('--set','A1','5','--add-sheet','Data sheet','--set','A1','=SUM([$Sheet1.A1:.A1])+A2','--set','A2','7','--set','B1','="Sheet1"','--sheet','Sheet1','--rename-sheet',"Bob's sheet",'--sheet','Data sheet','--move-sheet','1','--save')
        self.assertEqual(self.run_sheet('--list-sheets','--get','A1','--get','B1').stdout.splitlines(),['Data sheet',"Bob's sheet",'12','Sheet1'])
        self.assertIn(b"Bob",self.xml())
        before=self.file.read_bytes(); self.run_sheet('--rename-sheet',"Bob's sheet",'--save',ok=False); self.assertEqual(before,self.file.read_bytes())
        self.run_sheet('--sheet',"Bob's sheet",'--delete-sheet','--save')
        self.assertEqual(self.run_sheet('--list-sheets','--get','A1','--get','B1').stdout.splitlines(),['Data sheet','#REF!','Sheet1'])
        before=self.file.read_bytes(); self.run_sheet('--delete-sheet','--save',ok=False); self.assertEqual(before,self.file.read_bytes())

    def test_worksheet_metadata_protection(self):
        self.run_sheet('--add-sheet','Other','--save')
        with zipfile.ZipFile(self.file) as z: members={n:z.read(n) for n in z.namelist()}
        members['content.xml']=members['content.xml'].replace(b'</office:spreadsheet>',b'<table:database-ranges><table:database-range table:name="Area" table:target-range-address="Sheet1.A1:Sheet1.B2"/></table:database-ranges></office:spreadsheet>')
        with zipfile.ZipFile(self.file,'w') as z:
            for n,v in members.items(): z.writestr(n,v)
        self.run_sheet('--rename-sheet','New Name','--save')
        node=next(ET.fromstring(self.xml()).iter('{'+TAB+'}database-range'))
        self.assertEqual(node.get('{'+TAB+'}target-range-address'),"'New Name'.A1:'New Name'.B2")
        before=self.file.read_bytes(); self.run_sheet('--delete-sheet','--save',ok=False); self.assertEqual(before,self.file.read_bytes())
        self.run_sheet('--sheet','Other','--set','A1','=IF(1;2;INDIRECT("A1"))','--save')
        before=self.file.read_bytes(); self.run_sheet('--rename-sheet','Blocked','--save',ok=False); self.assertEqual(before,self.file.read_bytes())

    def test_worksheet_terminal_undo(self):
        import pexpect
        self.run_sheet('--add-sheet','Other','--save')
        rc=pathlib.Path(self.temp.name)/'rc'; rc.write_text('bind.rename-sheet = F7\nbind.move-sheet = F8\nbind.delete-sheet = F9\n')
        env={**os.environ,'HOME':self.temp.name,'TERM':'xterm','ODDSHEET_CONFIG':str(rc)}
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=6,dimensions=(24,100),env=env)
        try:
            ch.expect_exact('Sheet 1/2'); ch.send('\x1b[18~'); ch.expect_exact('Rename worksheet:'); ch.sendcontrol('u'); ch.send('Changed\r'); ch.expect_exact('Worksheet updated')
            ch.send('\x1b[19~'); ch.expect_exact('Move to position'); ch.sendcontrol('u'); ch.send('2\r'); ch.expect_exact('Sheet 2/2: Changed'); ch.expect_exact('Worksheet updated')
            ch.send('\x1b[20~'); ch.expect_exact('Delete current worksheet?'); ch.send('o'); ch.expect_exact('Sheet 1/1: Other'); ch.expect_exact('Worksheet updated')
            ch.sendcontrol('z'); ch.expect_exact('Sheet 2/2: Changed'); ch.sendcontrol('z'); ch.expect_exact('Sheet 1/2: Changed'); ch.sendcontrol('z'); ch.expect_exact('Sheet 1/2: Sheet1'); ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(self.run_sheet('--list-sheets').stdout.splitlines(),['Sheet1','Other'])

    def test_persistent_sheet_view(self):
        import pexpect
        self.run_sheet('--set','A1','FixedTitle','--add-sheet','Other','--save'); before=self.file.read_bytes()
        rc=pathlib.Path(self.temp.name)/'rc'; rc.write_text('bind.freeze = F7\n')
        env={**os.environ,'HOME':self.temp.name,'TERM':'xterm','ODDSHEET_CONFIG':str(rc)}
        def spawn(): return pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=6,dimensions=(24,100),env=env)
        ch=spawn()
        try:
            ch.expect_exact('Sheet 1/2'); ch.sendcontrol('g'); ch.expect_exact('Go to cell:'); ch.send('B2\r'); ch.expect_exact('B2'); ch.send('\x1b[18~'); ch.expect_exact('Frozen rows above'); ch.sendcontrol('g'); ch.expect_exact('Go to cell:'); ch.send('Z50\r'); ch.expect_exact('Z50'); ch.expect_exact('FixedTitle'); ch.expect_exact('Sheet 1/2')
            ch.send('\x1b[6~'); ch.expect_exact('Sheet 2/2'); ch.sendcontrol('g'); ch.expect_exact('Go to cell:'); ch.send('D5\r'); ch.expect_exact('D5'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        ch=spawn()
        try:
            ch.expect_exact('D5'); ch.expect_exact('Sheet 2/2'); ch.send('\x1b[5~'); ch.expect_exact('Z50'); ch.expect_exact('FixedTitle'); ch.expect_exact('Sheet 1/2'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(before,self.file.read_bytes())

    def test_crash_recovery_prompt(self):
        import pexpect, signal, time
        self.run_sheet('--set','A1','1','--save'); before=self.file.read_bytes()
        rc=pathlib.Path(self.temp.name)/'rc'; rc.write_text('autosave = 1\n')
        env={**os.environ,'HOME':self.temp.name,'TERM':'xterm','ODDSHEET_CONFIG':str(rc)}
        def spawn(): return pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=8,dimensions=(24,100),env=env)
        ch=spawn()
        try:
            ch.expect_exact('Sheet 1/1'); ch.send('42\r'); ch.expect_exact('Cell updated')
            deadline=time.monotonic()+6
            while time.monotonic()<deadline and not list(pathlib.Path(self.temp.name).glob('.oddsheet-recovery/*/recovery.ods')): time.sleep(.1)
            self.assertEqual(len(list(pathlib.Path(self.temp.name).glob('.oddsheet-recovery/*/recovery.ods'))),1)
            live=spawn()
            try:
                live.expect_exact('Sheet 1/1'); live.send('\x1bq'); live.expect(pexpect.EOF)
            finally: live.close(force=True)
            ch.kill(signal.SIGKILL); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        ch=spawn()
        try:
            ch.expect_exact('Recovery copy found'); ch.send('o'); ch.expect_exact('Recovered unsaved edits'); self.assertEqual(before,self.file.read_bytes()); ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(self.run_sheet('--get','A1').stdout.strip(),'42')
        self.assertFalse(list(pathlib.Path(self.temp.name).glob('.oddsheet-recovery/*/recovery.ods')))

    def test_shared_formatted_and_formula_clipboard(self):
        import pexpect
        ST='{urn:oasis:names:tc:opendocument:xmlns:style:1.0}'; FO='{urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0}'; NUM='{urn:oasis:names:tc:opendocument:xmlns:datastyle:1.0}'
        self.run_sheet('--set','A1','10','--set','B1','=A1*2','--format','B1','currency=2','--format','B1','bold','--format','B1','bg=#CCFFFF','--save')
        dest=pathlib.Path(self.temp.name)/'other.ods'
        subprocess.run([str(EXE),str(dest),'--set','C3','11','--save'],check=True,capture_output=True)
        rc=pathlib.Path(self.temp.name)/'rc'; rc.write_text('bind.shared-copy-formatted = F7\nbind.shared-paste = F8\n')
        env={**os.environ,'HOME':self.temp.name,'TERM':'xterm','ODDSHEET_CONFIG':str(rc)}
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=6,dimensions=(24,100),env=env)
        try:
            ch.expect_exact('Sheet 1/1'); ch.send('\x1b[C'); ch.expect_exact('B1'); ch.send('\x1b[18~'); ch.expect_exact('Copied 1 x 1 formatted cells'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        ch=pexpect.spawn(str(EXE),[str(dest)],encoding='utf-8',timeout=6,dimensions=(24,100),env=env)
        try:
            ch.expect_exact('Sheet 1/1'); ch.sendcontrol('g'); ch.expect_exact('Go to cell:'); ch.send('D3\r'); ch.expect_exact('D3'); ch.send('\x1b[19~'); ch.expect_exact('Formatted cells pasted'); ch.sendcontrol('z'); ch.sendcontrol('s'); ch.expect_exact('Saved')
            with zipfile.ZipFile(dest) as z: self.assertNotIn(b'Oddsheet_Shared_',z.read('content.xml'))
            ch.sendcontrol('y'); ch.expect_exact('$22.00'); ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(subprocess.check_output([str(EXE),str(dest),'--get','D3'],text=True).strip(),'22')
        with zipfile.ZipFile(dest) as z: root=ET.fromstring(z.read('content.xml'))
        style=next(x for x in root.iter(ST+'style') if x.get(ST+'name','').startswith('Oddsheet_Shared_'))
        self.assertEqual(style.find(ST+'text-properties').get(FO+'font-weight'),'bold'); self.assertEqual(style.find(ST+'table-cell-properties').get(FO+'background-color'),'#CCFFFF')
        self.assertTrue(any(x.get(ST+'name')==style.get(ST+'data-style-name') for x in root.iter(NUM+'currency-style')))

    def test_merge_unmerge_and_protection(self):
        T='{'+TAB+'}'; ST='{urn:oasis:names:tc:opendocument:xmlns:style:1.0}'
        self.run_sheet('--set','A1','Title','--set','D1','=2+3','--format','B2','bold','--merge','A1:B2','--save')
        root=ET.fromstring(self.xml()); anchor=next(root.iter(T+'table-cell'))
        self.assertEqual(anchor.get(T+'number-columns-spanned'),'2'); self.assertEqual(anchor.get(T+'number-rows-spanned'),'2')
        covered=list(root.iter(T+'covered-table-cell')); self.assertEqual(len(covered),3); self.assertTrue(any(c.get(T+'style-name') for c in covered))
        before=self.file.read_bytes(); self.run_sheet('--set','B2','bad','--save',ok=False); self.assertEqual(before,self.file.read_bytes())
        self.run_sheet('--set','A1','Changed','--unmerge','A1','--save')
        self.assertEqual(self.run_sheet('--get','A1','--get','D1').stdout.splitlines(),['Changed','5'])
        self.assertFalse(list(ET.fromstring(self.xml()).iter(T+'covered-table-cell')))
        self.run_sheet('--set','B2','Keep','--save'); before=self.file.read_bytes()
        self.run_sheet('--merge','A1:B2','--save',ok=False); self.assertEqual(before,self.file.read_bytes())

    def test_merge_terminal_undo(self):
        import pexpect
        T='{'+TAB+'}'
        self.run_sheet('--set','A1','Title','--save')
        rc=pathlib.Path(self.temp.name)/'rc'; rc.write_text('bind.merge = F7\n')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env={**os.environ,'TERM':'xterm','ODDSHEET_CONFIG':str(rc)})
        try:
            ch.expect_exact('Sheet 1/1'); ch.sendcontrol('k'); ch.send('\x1b[C'); ch.expect_exact('B1'); ch.send('\x1b[18~'); ch.expect_exact('Cells merged'); ch.sendcontrol('z'); ch.sendcontrol('s'); ch.expect_exact('Saved')
            self.assertFalse(list(ET.fromstring(self.xml()).iter(T+'covered-table-cell')))
            ch.sendcontrol('y'); ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertTrue(list(ET.fromstring(self.xml()).iter(T+'covered-table-cell')))

    def test_named_style_management(self):
        ST='{urn:oasis:names:tc:opendocument:xmlns:style:1.0}'; T='{'+TAB+'}'
        self.run_sheet('--set','A1','12','--new-style','Money','-','--edit-style','Money','currency=2','--new-style','Child','Money','--format','A1','style=Child','--rename-style','Money','Funds','--save')
        before=self.file.read_bytes(); self.run_sheet('--reparent-style','Funds','Child','--save',ok=False); self.run_sheet('--delete-style','Funds','--save',ok=False); self.assertEqual(before,self.file.read_bytes())
        self.run_sheet('--rename-style','Child','Total','--reparent-style','Total','-','--delete-style','Funds','--save')
        self.assertEqual(self.run_sheet('--list-named-styles').stdout.splitlines(),['Total'])
        self.assertEqual(next(ET.fromstring(self.xml()).iter(T+'table-cell')).get(T+'style-name'),'Total')

    def test_vertical_alignment_and_multiline(self):
        import pexpect
        ST='{urn:oasis:names:tc:opendocument:xmlns:style:1.0}'
        self.run_sheet('--set','A1','first\nsecond','--format','A1','bottom','--format','A1','border','--row-height','A1','4','--save')
        root=ET.fromstring(self.xml()); self.assertTrue(any(x.get(ST+'vertical-align')=='bottom' for x in root.iter(ST+'table-cell-properties')))
        rc=pathlib.Path(self.temp.name)/'rc'; rc.write_text('borders = unicode\n')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env={**os.environ,'TERM':'xterm','LC_ALL':'C.UTF-8','ODDSHEET_CONFIG':str(rc)})
        try:
            ch.expect_exact('┌'); ch.expect_exact('│'); ch.expect_exact('second'); ch.expect_exact('Sheet 1/1')
            ch.send('\r'); ch.expect_exact('A1:'); ch.sendcontrol('o'); ch.send('third\r'); ch.expect_exact('Cell updated'); ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(self.run_sheet('--get','A1').stdout,'first\nsecond\nthird\n')

    def test_horizontal_merge_print(self):
        import shutil
        dest=pathlib.Path(self.temp.name)/'merged.ps'
        self.run_sheet('--set','A1','Merged title','--merge','A1:B1','--save')
        self.run_sheet('--print-ps',str(dest),'A1:B1','grid')
        self.assertIn(b'(Merged title)',dest.read_bytes())
        if shutil.which('gs'): subprocess.run(['gs','-q','-dNOPAUSE','-dBATCH','-sDEVICE=nullpage',str(dest)],check=True)

    def test_vertical_merge_print(self):
        import shutil
        dest=pathlib.Path(self.temp.name)/'vertical.ps'
        self.run_sheet('--set','A1','Vertical title','--format','A1','bottom','--merge','A1:B3','--save')
        result=self.run_sheet('--print-ps',str(dest),'A1:B3','grid')
        ps=dest.read_text()
        self.assertEqual(ps.count('(Vertical title)'),1)
        self.assertEqual(ps.count('rectstroke'),1)
        self.assertNotIn('unsupported print settings',result.stderr)
        if shutil.which('gs'): subprocess.run(['gs','-q','-dNOPAUSE','-dBATCH','-sDEVICE=nullpage',str(dest)],check=True)

    def test_vertical_merge_terminal(self):
        import pexpect
        self.run_sheet('--set','A1','Vertical title','--format','A1','bottom','--merge','A1:B3','--save')
        rc=pathlib.Path(self.temp.name)/'rc'; rc.write_text('borders = unicode\n')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env={**os.environ,'TERM':'xterm','LC_ALL':'C.UTF-8','ODDSHEET_CONFIG':str(rc)})
        try:
            ch.expect_exact('Vertical title') # formula bar
            ch.expect_exact('      3')
            ch.expect_exact('Vertical title') # bottom of merged rectangle
            ch.expect_exact('Sheet 1/1')
            ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_partial_merge_print_warns(self):
        dest=pathlib.Path(self.temp.name)/'partial.ps'
        self.run_sheet('--set','A1','Merged','--merge','A1:B3','--save')
        result=self.run_sheet('--print-ps',str(dest),'A2:B3','grid')
        self.assertIn('unsupported print settings',result.stderr)
        self.assertNotIn('(Merged)',dest.read_text())

    def test_postscript_export(self):
        import shutil
        dest=pathlib.Path(self.temp.name)/'sheet.ps'
        self.run_sheet('--set','A1','Résumé (a) \\ test','--set','B2','1234.5','--set','B3','=B2*2','--format','B2:B3','currency=2','--format','A1','bold','--save')
        original=self.file.read_bytes()
        self.run_sheet('--print-ps',str(dest),'A1:B3','landscape,fit,grid,headings')
        data=dest.read_bytes()
        self.assertTrue(data.startswith(b'%!PS-Adobe-3.0'))
        self.assertIn(b'%%Pages: 1',data)
        self.assertIn(b'/PageSize [792.000 612.000]',data)
        self.assertIn(b'$2,469.00',data)
        self.assertIn(b'F5 ',data)
        self.assertEqual(self.file.read_bytes(),original)
        self.run_sheet('--print-ps',str(dest),'auto','native',ok=False)
        self.assertEqual(dest.read_bytes(),data)
        self.run_sheet('--print-ps',str(self.file),'auto','native',ok=False)
        self.assertEqual(self.file.read_bytes(),original)
        if shutil.which('gs'):
            subprocess.run(['gs','-q','-dBATCH','-dNOPAUSE','-sDEVICE=nullpage',str(dest)],check=True)

    def test_postscript_pagination_and_limits(self):
        dest=pathlib.Path(self.temp.name)/'pages.ps'
        self.run_sheet('--set','H80','end','--print-ps',str(dest),'A1:H80','portrait,grid')
        data=dest.read_text()
        self.assertIn('%%Pages: 4',data)
        self.assertEqual(data.count('showpage'),4)
        self.assertIn('(end) show',data)
        self.run_sheet('--print-ps',str(dest)+'2','A1:XFD1048576','native',ok=False)
        self.assertFalse(pathlib.Path(str(dest)+'2').exists())
        self.run_sheet('--print-ps',str(dest)+'3','A1:B2','unknown',ok=False)
        self.assertFalse(pathlib.Path(str(dest)+'3').exists())

    def test_postscript_native_layout(self):
        import shutil
        sty='urn:oasis:names:tc:opendocument:xmlns:style:1.0'
        fo='urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0'
        source=f'''<o:document-content xmlns:o="{OFF}" xmlns:t="{TAB}" xmlns:x="{TXT}" xmlns:s="{sty}" xmlns:f="{fo}"><o:automatic-styles><s:style s:name="Tab" s:family="table" s:master-page-name="Print"/><s:style s:name="Wide" s:family="table-column"><s:table-column-properties s:column-width="72pt"/></s:style><s:style s:name="Break" s:family="table-row"><s:table-row-properties s:row-height="15pt" f:break-before="page"/></s:style></o:automatic-styles><o:body><o:spreadsheet><t:table t:name="Test Sheet" t:style-name="Tab" t:print-ranges="$'Test Sheet'.$A$1:.$B$4"><t:table-header-columns><t:table-column t:style-name="Wide"/></t:table-header-columns><t:table-column t:style-name="Wide"/><t:table-header-rows><t:table-row><t:table-cell o:value-type="string"><x:p>TITLE</x:p></t:table-cell></t:table-row></t:table-header-rows><t:table-row><t:table-cell o:value-type="string"><x:p>First</x:p></t:table-cell></t:table-row><t:table-row t:style-name="Break"><t:table-cell o:value-type="string"><x:p>Second</x:p></t:table-cell></t:table-row><t:table-row t:visibility="collapse"><t:table-cell o:value-type="string"><x:p>HIDDEN</x:p></t:table-cell></t:table-row><t:table-row><t:table-cell o:value-type="string"><x:p>OUTSIDE</x:p></t:table-cell></t:table-row></t:table></o:spreadsheet></o:body></o:document-content>'''
        styles=f'''<o:document-styles xmlns:o="{OFF}" xmlns:s="{sty}" xmlns:f="{fo}" xmlns:x="{TXT}"><o:automatic-styles><s:page-layout s:name="P"><s:page-layout-properties f:page-width="400pt" f:page-height="500pt" f:margin="20pt" s:scale-to="75%"/></s:page-layout></o:automatic-styles><o:master-styles><s:master-page s:name="Print" s:page-layout-name="P"><s:header s:display="false"/><s:footer><x:p>Page <x:page-number>0</x:page-number> of <x:page-count>0</x:page-count></x:p></s:footer></s:master-page></o:master-styles></o:document-styles>'''
        with zipfile.ZipFile(self.file,'w') as z:
            z.writestr('mimetype',MIME); z.writestr('content.xml',source); z.writestr('styles.xml',styles); z.writestr('META-INF/manifest.xml','<manifest/>')
        dest=pathlib.Path(self.temp.name)/'native.ps'
        self.run_sheet('--print-ps',str(dest),'auto','native')
        data=dest.read_text()
        self.assertIn('%%Pages: 2',data); self.assertIn('/PageSize [400.000 500.000]',data)
        self.assertIn('0.750000 0.750000 scale',data)
        self.assertEqual(data.count('(TITLE) show'),2)
        self.assertIn('(Page 2 of 2) show',data); self.assertNotIn('HIDDEN',data); self.assertNotIn('OUTSIDE',data)
        if shutil.which('gs'):
            subprocess.run(['gs','-q','-dBATCH','-dNOPAUSE','-sDEVICE=nullpage',str(dest)],check=True)

    def test_postscript_repeated_columns(self):
        dest=pathlib.Path(self.temp.name)/'titles.ps'
        self.run_sheet('--set','A1','ROW LABEL','--set','H1','end','--print-ps',str(dest),'A1:H1','repeat-cols=1,repeat-rows=1')
        data=dest.read_text(); self.assertIn('%%Pages: 2',data); self.assertEqual(data.count('(ROW LABEL) show'),2); self.assertIn('(end) show',data)

    def test_postscript_interactive(self):
        import pexpect
        dest=pathlib.Path(self.temp.name)/'interactive.ps'
        self.run_sheet('--set','A1','hello','--save')
        rc=pathlib.Path(self.temp.name)/'rc'; rc.write_text('mouse = off\n')
        env={**os.environ,'TERM':'xterm','ODDSHEET_CONFIG':str(rc)}
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env=env)
        try:
            ch.expect_exact('Sheet 1/1'); ch.sendcontrol('p'); ch.expect_exact('PostScript output file'); ch.send(str(dest)+'\r'); ch.expect_exact('Print range'); ch.send('\r'); ch.expect_exact('Use saved page setup'); ch.send('\r'); ch.expect_exact('Wrote 1 PostScript page'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
            self.assertTrue(dest.exists())
        finally: ch.close(force=True)

    def test_menu_borders_and_mouse(self):
        import pexpect
        rc=pathlib.Path(self.temp.name)/'rc'
        rc.write_text('borders = unicode\nmouse = on\n')
        env={**os.environ,'TERM':'xterm','LC_ALL':'C.UTF-8','ODDSHEET_CONFIG':str(rc)}
        self.run_sheet('--set','A1','test','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env=env)
        try:
            ch.expect_exact('Sheet 1/1'); ch.send('\x1bv'); ch.expect_exact('┌'); ch.expect_exact('├'); ch.expect_exact('└')
            # View begins at column 28; separator after Refresh is row 6.
            ch.send('\x1b[<0;30;6M'); ch.expect_exact(pexpect.TIMEOUT,timeout=.2)  # separator is inert, no redraw
            ch.send('\x1b[<0;30;7M'); ch.expect('Frozen|Freeze'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_short_menu_and_confirmation(self):
        import pexpect
        rc=pathlib.Path(self.temp.name)/'rc'; rc.write_text('borders = ascii\nmouse = off\n')
        env={**os.environ,'TERM':'linux','LC_ALL':'C','ODDSHEET_CONFIG':str(rc)}
        self.run_sheet('--set','A1','test','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(12,80),env=env)
        try:
            ch.expect_exact('Sheet 1/1'); ch.send('\x1be'); ch.expect_exact('+---'); ch.send('\x1b[B'*18); ch.expect_exact('Select whole columns'); ch.send('\x1b'); ch.send('\x1b');
            ch.send('42\r'); ch.expect_exact('Cell updated'); ch.send('\x1bq'); ch.expect_exact('Unsaved changes.'); ch.expect_exact('[ Cancel ]'); ch.send('\r'); ch.expect_exact('Sheet 1/1'); ch.send('\x1bq'); ch.expect_exact('[ Cancel ]'); ch.send('\t\r'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(self.run_sheet('--get','A1').stdout.strip(),'test')

    def test_vt100_menu_borders(self):
        import pexpect
        rc=pathlib.Path(self.temp.name)/'rc'; rc.write_text('borders = vt100\n')
        env={**os.environ,'TERM':'linux','LC_ALL':'C','ODDSHEET_CONFIG':str(rc)}
        self.run_sheet('--set','A1','test','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,80),env=env)
        try:
            ch.expect_exact('Sheet 1/1'); ch.send('\x1bf'); ch.expect_exact('\x1b(0l\x1b(B'); ch.expect_exact('\x1b(0j\x1b(B'); ch.send('\x1b'); ch.expect_exact('Sheet 1/1'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_typed_formula_results(self):
        self.run_sheet('--set','A1','café','--set','B1','=LEFT(A1;3)&"!"','--set','B2','=LEN(A1)','--set','B3','=IFERROR(1/0;"fallback")','--set','B4','=IF(0;1/0;"")','--set','B5','=ISBLANK(B4)','--save')
        self.assertEqual(self.run_sheet('--get','B1','--get','B2','--get','B3','--get','B4','--get','B5').stdout.splitlines(),['caf!','4','fallback','','0'])
        self.assertIn(b'osoffice:string-value="caf!"',self.xml())
        self.run_sheet('--set','A1','tea','--save')
        self.assertEqual(self.run_sheet('--get','B1').stdout.strip(),'tea!')
    def test_function_families(self):
        formulas=['=MEDIAN(A1:A3)','=STDEV(A1:A3)','=COUNT(A1:A3)','=SUMSQ(A1:A3)','=LARGE(A1:A3;2)','=PMT(0;10;100)','=FV(0;10;-10;0)','=MOD(-3;2)','=ROUNDUP(1.23;1)','=FACT(5)','=WEEKDAY(DATE(2026;12;28);2)','=SUBSTITUTE("a b a";"a";"x";2)','=IFNA(MATCH(7;A1:A3;0);99)']
        args=['--set','A1','2','--set','A2','4','--set','A3','6']
        for i,f in enumerate(formulas,1): args+=['--set',f'B{i}',f,'--get',f'B{i}']
        self.assertEqual(self.run_sheet(*args,'--save').stdout.splitlines(),['4','2','3','56','4','-10','100','1','1.3','120','1','a b x','99'])
    def test_lookup_conditional_database(self):
        args=['--set','A1','Item','--set','B1','Price','--set','A2','Apple','--set','B2','10','--set','A3','Pear','--set','B3','20','--set','A4','Apple','--set','B4','30','--set','D1','Item','--set','D2','Apple']
        formulas=['=DSUM(A1:B4;"Price";D1:D2)','=VLOOKUP("Pear";A2:B4;2;0)','=SUMIFS(B2:B4;A2:A4;"Apple";B2:B4;">10")','=COUNTIF(A2:A4;"Apple")','=AVERAGEIF(A2:A4;"Apple";B2:B4)','=INDEX(A2:B4;2;1)','=MATCH("Pear";A2:A4;0)','=DCOUNT(A1:B4;2;D1:D2)']
        for i,f in enumerate(formulas,1): args+=['--set',f'E{i}',f,'--get',f'E{i}']
        self.assertEqual(self.run_sheet(*args,'--save').stdout.splitlines(),['40','20','30','2','20','Pear','2','2'])
    def test_sort_stable_and_reject_unsupported_formulas(self):
        self.run_sheet('--set','A1','Key','--set','B1','Name','--set','A2','3','--set','B2','Three','--set','A3','1','--set','B3','First','--set','A4','1','--set','B4','Second','--format','B4','bold','--sort','A1:B4','1','asc','header','--save')
        self.assertEqual(self.run_sheet('--get','B1','--get','B2','--get','B3','--get','B4').stdout.splitlines(),['Name','First','Second','Three'])
        self.run_sheet('--set','A2','=INDIRECT("A1")','--save'); before=self.file.read_bytes()
        self.run_sheet('--sort','A1:B4','1','desc','header','--save',ok=False)
        self.assertEqual(before,self.file.read_bytes())
    def test_preferences_and_recovery(self):
        import pexpect
        home=self.temp.name; rc=pathlib.Path(home)/'.oddsheetrc'
        rc.write_text('theme = amber\nmouse = off\nautosave = 1\nbind.save = F9\n')
        env={**os.environ,'HOME':home,'TERM':'xterm','ODDSHEET_CONFIG':str(rc)}
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=8,dimensions=(24,100),env=env)
        try:
            ch.expect_exact('\x1b[0;33;40m'); ch.send('42\r'); ch.expect('Cell updated')
            import time
            deadline=time.monotonic()+5; copies=[]
            while time.monotonic()<deadline:
                copies=list(pathlib.Path(home).glob('.oddsheet-recovery/*/recovery.ods'))
                if copies: break
                time.sleep(.1)
            self.assertEqual(len(copies),1); self.assertFalse(self.file.exists())
            self.assertEqual(subprocess.check_output([str(EXE),str(copies[0]),'--get','A1'],text=True).strip(),'42')
            ch.send('\x1b[20~'); ch.expect('Saved'); self.assertTrue(self.file.exists())
            self.assertFalse(list(pathlib.Path(home).glob('.oddsheet-recovery/*/recovery.ods')))
            ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
    def test_shared_values(self):
        import pexpect
        rc=pathlib.Path(self.temp.name)/'.oddsheetrc'; rc.write_text('bind.shared-copy = F7\nbind.shared-paste = F8\n')
        env={**os.environ,'HOME':self.temp.name,'ODDSHEET_CONFIG':str(rc),'TERM':'xterm'}
        self.run_sheet('--set','A1','17','--save')
        for path,seq,msg in [(self.file,'\x1b[18~','Copied 1 x 1 values'),(pathlib.Path(self.temp.name)/'other.ods','\x1b[19~','Values pasted')]:
            ch=pexpect.spawn(str(EXE),[str(path)],encoding='utf-8',timeout=5,dimensions=(24,100),env=env)
            try:
                ch.expect('Oddsheet 0.9'); ch.send(seq); ch.expect(msg); ch.sendcontrol('s'); ch.expect('Saved|No changes'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
            finally: ch.close(force=True)
        self.assertEqual(subprocess.check_output([str(EXE),str(path),'--get','A1'],text=True).strip(),'17')
    def test_large_sparse_axis_formats(self):
        ST='urn:oasis:names:tc:opendocument:xmlns:style:1.0'; FO='urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0'
        self.run_sheet('--set','A1','100','--set','B1','=A1*2','--format','B1','currency=2','--format','A1:XFD1','bold','--format','B1:B1048576','italic','--save')
        raw=self.xml(); self.assertLess(len(raw),10000)
        root=ET.fromstring(raw); rows=root.findall('.//table:table-row',NS)
        self.assertEqual(sum(int(r.get('{'+TAB+'}number-rows-repeated','1')) for r in rows),1048576)
        self.assertEqual(sum(int(c.get('{'+TAB+'}number-columns-repeated','1')) for c in rows[0]),16384)
        stylemap={x.get('{'+ST+'}name'):x for x in root.iter('{'+ST+'}style')}
        b=stylemap[rows[0][1].get('{'+TAB+'}style-name')]
        self.assertTrue(b.get('{'+ST+'}data-style-name')); self.assertEqual(b.find('{'+ST+'}text-properties').get('{'+FO+'}font-weight'),'bold'); self.assertEqual(b.find('{'+ST+'}text-properties').get('{'+FO+'}font-style'),'italic')
        self.assertEqual(self.run_sheet('--get','B1').stdout.strip(),'200')
        self.run_sheet('--set','B1048576','37','--save'); self.assertEqual(self.run_sheet('--get','B1048576').stdout.strip(),'37')
    def test_large_range_preserves_column_default_boundaries(self):
        ST='urn:oasis:names:tc:opendocument:xmlns:style:1.0'; FO='urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0'
        raw=self.fixture('<t:table-column t:default-cell-style-name="one" t:number-columns-repeated="2"/><t:table-column t:default-cell-style-name="two" t:number-columns-repeated="2"/><t:table-row t:number-rows-repeated="1000"><t:table-cell t:number-columns-repeated="4"/></t:table-row>')
        styles=f'<o:automatic-styles xmlns:s="{ST}" xmlns:f="{FO}"><s:style s:name="one" s:family="table-cell"><s:text-properties f:color="#FF0000"/></s:style><s:style s:name="two" s:family="table-cell"><s:text-properties f:color="#0000FF"/></s:style></o:automatic-styles>'
        with zipfile.ZipFile(self.file,'a') as z:
            members={n:z.read(n) for n in z.namelist()}
        members['content.xml']=raw.replace('<o:body>',styles+'<o:body>').encode()
        with zipfile.ZipFile(self.file,'w') as z:
            for n,data in members.items(): z.writestr(n,data)
        self.run_sheet('--format','A1:D1000','bold','--save')
        root=ET.fromstring(self.xml()); cells=root.findall('.//table:table-cell',NS)
        self.assertEqual([c.get('{'+TAB+'}number-columns-repeated') for c in cells],['2','2'])
        stylemap={x.get('{'+ST+'}name'):x for x in root.iter('{'+ST+'}style')}
        self.assertEqual([stylemap[c.get('{'+TAB+'}style-name')].find('{'+ST+'}text-properties').get('{'+FO+'}color') for c in cells],['#FF0000','#0000FF'])
    def test_multikey_sort_typed_currency(self):
        rows=[]
        for key,money,text in [(2,12,'A'),(1,8,'B'),(1,15,'C'),(1,15,'D')]:
            rows.append(f'<t:table-row><t:table-cell o:value-type="float" o:value="{key}"><x:p>{key}</x:p></t:table-cell><t:table-cell o:value-type="currency" o:currency="CAD" o:value="{money}"><x:p>${money}.00</x:p></t:table-cell><t:table-cell o:value-type="string"><x:p>{text}</x:p></t:table-cell></t:table-row>')
        self.fixture(''.join(rows)); self.run_sheet('--sort-keys','A1:C4','1a,2d','noheader','--save')
        self.assertEqual(self.run_sheet('--get','C1','--get','C2','--get','C3','--get','C4').stdout.splitlines(),['C','D','B','A'])
        root=ET.fromstring(self.xml()); vals=[r[1] for r in root.findall('.//table:table-row',NS)]
        self.assertEqual([v.get('{'+OFF+'}value') for v in vals],['15','15','8','12'])
        self.assertTrue(all(v.get('{'+OFF+'}currency')=='CAD' for v in vals))
    def test_heading_selection_and_filter(self):
        import pexpect
        self.run_sheet('--set','A1','Header','--set','A2','1','--set','A3','8','--set','A4','3','--set','A5','9','--save')
        rc=pathlib.Path(self.temp.name)/'.oddsheetrc'; rc.write_text('bind.filter = F7\nbind.clear-filter = F8\nbind.go-to = Ctrl-G\n')
        env={**os.environ,'HOME':self.temp.name,'ODDSHEET_CONFIG':str(rc),'TERM':'xterm'}
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env=env)
        try:
            ch.expect('Oddsheet 0.9'); ch.send('\x1b[<0;10;4M\x1b[<0;10;4m'); ch.expect_exact('[columns selected]')
            ch.send('\x1b[<0;3;5M\x1b[<0;3;5m'); ch.expect_exact('[rows selected]'); ch.send('\x1b'); __import__('time').sleep(.15); ch.expect_exact('Sheet 1/1')
            ch.sendcontrol('g'); ch.expect('Go to cell:'); ch.send('A1\r'); ch.expect('A1'); ch.sendcontrol('k'); ch.send('\x1b[B'*4); ch.expect('A5')
            ch.send('\x1b[18~'); ch.expect('Filter key column'); ch.send('\r'); ch.expect('Filter comparison'); ch.send('\x1b[B'*4+'\r'); ch.expect('Compare with value:'); ch.send('5\r'); ch.expect('Filter criteria'); ch.send('\r'); ch.expect('First row contains headings'); ch.send('\r'); ch.expect('Filter: 2 matching rows')
            ch.send('\x1b[B'); ch.expect_exact('A3'); ch.send('\x1b[B'); ch.expect_exact('A5'); ch.send('\x1b[19~'); ch.expect('Filter cleared'); ch.send('\x1b[A'); ch.expect_exact('A4'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
    def test_sort_large_range(self):
        rows=[]
        for key in reversed(range(400)):
            rows.append(f'<t:table-row><t:table-cell o:value-type="float" o:value="{key}"><x:p>{key}</x:p></t:table-cell><t:table-cell o:value-type="float" o:value="{key*2}"><x:p>{key*2}</x:p></t:table-cell></t:table-row>')
        self.fixture(''.join(rows)); self.run_sheet('--sort','A1:B400','1','asc','noheader','--save')
        self.assertEqual(self.run_sheet('--get','A1','--get','B1','--get','A400','--get','B400').stdout.splitlines(),['0','0','399','798'])
    def test_axis_format_terminal_undo(self):
        import pexpect
        self.run_sheet('--set','A1','17','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect('Oddsheet 0.9'); ch.send('\x1br'); ch.expect_exact('[rows selected]'); ch.sendcontrol('b'); ch.expect('Cell formatting applied')
            ch.sendcontrol('z'); ch.expect('Oddsheet 0.9'); ch.sendcontrol('y'); ch.expect('Oddsheet 0.9'); ch.send('\x00'); ch.expect_exact('[columns selected]'); ch.send('\x1bi'); ch.expect('Cell formatting applied'); ch.sendcontrol('s'); ch.expect('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        root=ET.fromstring(self.xml()); rows=root.findall('.//table:table-row',NS)
        self.assertEqual(sum(int(r.get('{'+TAB+'}number-rows-repeated','1')) for r in rows),1048576)
        self.assertEqual(sum(int(c.get('{'+TAB+'}number-columns-repeated','1')) for c in rows[0]),16384)
    def test_native_format_range_preserves_formula_and_inheritance(self):
        ST='urn:oasis:names:tc:opendocument:xmlns:style:1.0'; FO='urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0'; NUM='urn:oasis:names:tc:opendocument:xmlns:datastyle:1.0'
        self.run_sheet('--set','A1','1234.5','--set','B1','=A1*2','--format','A1:B1','currency=2','--format','A1','bold','--format','A1','fg=#FF0000','--format','A1','center','--save')
        root=ET.fromstring(self.xml()); cells=root.findall('.//table:table-cell',NS)
        styles={x.get('{'+ST+'}name'):x for x in root.iter('{'+ST+'}style')}
        a=styles[cells[0].get('{'+TAB+'}style-name')]; b=styles[cells[1].get('{'+TAB+'}style-name')]
        self.assertEqual(a.find('{'+ST+'}text-properties').get('{'+FO+'}font-weight'),'bold')
        self.assertEqual(a.find('{'+ST+'}text-properties').get('{'+FO+'}color'),'#FF0000')
        self.assertEqual(a.find('{'+ST+'}paragraph-properties').get('{'+FO+'}text-align'),'center')
        self.assertEqual(a.get('{'+ST+'}data-style-name'),b.get('{'+ST+'}data-style-name'))
        self.assertEqual(len(list(root.iter('{'+NUM+'}currency-style'))),1)
        self.assertEqual(self.run_sheet('--get','B1').stdout.strip(),'2469')
        self.run_sheet('--format','A1','normal','--format','A1','percent=1','--save')
        root=ET.fromstring(self.xml()); a=next(x for x in root.iter('{'+ST+'}style') if x.get('{'+ST+'}name')==root.find('.//table:table-cell',NS).get('{'+TAB+'}style-name'))
        self.assertEqual(a.find('{'+ST+'}text-properties').get('{'+FO+'}font-weight'),'normal')
        self.assertEqual(a.find('{'+ST+'}text-properties').get('{'+FO+'}color'),'#FF0000')
        self.assertEqual(next(root.iter('{'+NUM+'}percentage-style')).find('{'+NUM+'}text').text,'%')
    def test_style_application_preserves_rich_payload_and_rollback(self):
        ST='urn:oasis:names:tc:opendocument:xmlns:style:1.0'
        self.fixture('<t:table-row><t:table-cell o:value-type="string"><x:p>One <x:span>two</x:span></x:p></t:table-cell><t:covered-table-cell/></t:table-row>')
        original=self.file.read_bytes(); self.run_sheet('--format','A1:B1','bold','--save',ok=False); self.assertEqual(original,self.file.read_bytes())
        self.run_sheet('--format','A1','bold','--save'); root=ET.fromstring(self.xml())
        self.assertEqual(root.find('.//text:span',NS).text,'two')
        name=root.find('.//table:table-cell',NS).get('{'+TAB+'}style-name')
        self.assertIn(name,self.run_sheet('--list-styles').stdout.splitlines())
        self.run_sheet('--format','A2','style='+name,'--save')
        root=ET.fromstring(self.xml()); self.assertEqual(root.findall('.//table:table-cell',NS)[-1].get('{'+TAB+'}style-name'),name)
    def test_currency_edit_preserves_type(self):
        self.fixture('<t:table-row><t:table-cell o:value-type="currency" o:currency="CAD" o:value="12"><x:p>$12.00</x:p></t:table-cell></t:table-row>')
        self.run_sheet('--set','A1','19.5','--save'); cell=ET.fromstring(self.xml()).find('.//table:table-cell',NS)
        self.assertEqual(cell.get('{'+OFF+'}value-type'),'currency'); self.assertEqual(cell.get('{'+OFF+'}currency'),'CAD'); self.assertEqual(cell.get('{'+OFF+'}value'),'19.5')
    def test_format_undo_and_formatted_clipboard(self):
        import pexpect
        self.run_sheet('--set','A1','2','--set','A2','7','--set','B1','=A1*2','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect('Oddsheet 0.9'); ch.sendcontrol('g'); ch.expect('Go to cell:'); ch.send('B1\r'); ch.expect('B1')
            ch.send('\x1bm'); ch.send('b'); ch.expect('Cell formatting applied')
            ch.sendcontrol('z'); ch.expect('Oddsheet 0.9'); ch.sendcontrol('y'); ch.expect('Oddsheet 0.9')
            ch.send('\x1be'); ch.send('y'); ch.expect('Copied 1 x 1 formatted cells')
            ch.send('\x1b[B'); ch.expect('B2'); ch.sendcontrol('v'); ch.expect('Formatted cells pasted')
            ch.sendcontrol('s'); ch.expect('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        root=ET.fromstring(self.xml()); cells=root.findall('.//table:table-cell',NS)
        self.assertEqual(cells[1].get('{'+TAB+'}style-name'),cells[3].get('{'+TAB+'}style-name'))
        self.assertEqual(self.run_sheet('--get','B2').stdout.strip(),'14')
    def test_structural_rows_and_columns(self):
        p=self.run_sheet('--set','A1','5','--set','A2','7','--set','B1','=SUM(A1:A2)',
                         '--add-sheet','Second','--set','A1','=[$Sheet1.$A$2]',
                         '--sheet','Sheet1','--insert-row','A2','--get','B1','--get','A3',
                         '--insert-column','A1','--get','C1','--sheet','Second','--get','A1','--save')
        self.assertEqual(p.stdout.splitlines(),['12','7','12','7'])
        p=self.run_sheet('--sheet','Sheet1','--delete-row','A3','--get','C1',
                         '--delete-column','A1','--get','B1','--sheet','Second','--get','A1','--save')
        self.assertEqual(p.stdout.splitlines(),['5','5','#REF!'])
        self.assertEqual(self.run_sheet('--sheet','Second','--get','A1').stdout.strip(),'#REF!')
    def test_structural_sparse_boundary(self):
        self.fixture('<t:table-column t:number-columns-repeated="16384"/><t:table-row t:number-rows-repeated="1048576"><t:table-cell t:number-columns-repeated="16384"/></t:table-row>')
        self.run_sheet('--insert-row','A2','--insert-column','B1','--set','XFD1048576','9','--save')
        self.assertLess(len(self.xml()),10000)
        original=self.file.read_bytes()
        self.run_sheet('--insert-row','A1','--save',ok=False)
        self.assertEqual(self.file.read_bytes(),original)
    def test_structural_refuse_dynamic_and_merged(self):
        self.run_sheet('--set','A1','=IF(1;2;INDIRECT("A2"))','--save')
        original=self.file.read_bytes()
        self.run_sheet('--insert-row','A1','--save',ok=False)
        self.assertEqual(self.file.read_bytes(),original)
        self.fixture('<t:table-row><t:table-cell t:number-columns-spanned="2"/><t:covered-table-cell/></t:table-row>')
        original=self.file.read_bytes()
        self.run_sheet('--delete-column','A1','--save',ok=False)
        self.assertEqual(self.file.read_bytes(),original)
    def test_structural_terminal_undo(self):
        import pexpect
        self.run_sheet('--set','A1','5','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect('Oddsheet 0.9'); ch.send('\x1bn'); ch.send('r'); ch.expect('Structural edit complete')
            ch.sendcontrol('z'); ch.expect('Oddsheet 0.9'); ch.sendcontrol('y'); ch.expect('Oddsheet 0.9')
            ch.sendcontrol('s'); ch.expect('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(self.run_sheet('--get','A1','--get','A2').stdout.splitlines(),['','5'])
    def test_arithmetic_recalculation_roundtrip(self):
        p = self.run_sheet('--set','A1','12','--set','A2','3','--set','B1','=SUM(A1:A2)*2','--get','B1','--set','A1','20','--get','B1','--save')
        self.assertEqual(p.stdout.splitlines(), ['30','46'])
        self.assertEqual(self.run_sheet('--get','B1').stdout.strip(), '46')
        root=ET.fromstring(self.xml())
        cell=next(x for x in root.findall('.//table:table-cell',NS) if x.get('{'+TAB+'}formula'))
        self.assertEqual(cell.get('{'+TAB+'}formula'),'osof:=SUM([.A1:.A2])*2')
        self.assertEqual(cell.get('{'+OFF+'}value'),'46')
        with zipfile.ZipFile(self.file) as z:
            self.assertEqual(z.infolist()[0].filename,'mimetype')
            self.assertEqual(z.infolist()[0].compress_type,zipfile.ZIP_STORED)
    def test_aggregates_and_scientific_notation(self):
        p=self.run_sheet('--set','A1','2','--set','A2','8','--set','A3','label','--set','B1','=AVERAGE(A1:A4)','--set','B2','=COUNT(A1:A4)','--set','B3','=MIN(A1:A4)+MAX(A1:A4)','--set','B4','=1e3+2^3','--get','B1','--get','B2','--get','B3','--get','B4')
        self.assertEqual(p.stdout.splitlines(),['5','2','10','1008'])
    def test_errors_and_cycles(self):
        p=self.run_sheet('--set','A1','=B1','--set','B1','=A1','--set','C1','=1/0','--set','D1','=A1+1','--get','A1','--get','C1','--get','D1','--save')
        self.assertEqual(p.stdout.splitlines(),['#CYCLE!','#DIV/0!','#CYCLE!'])
    def test_sparse_and_multiple_sheets(self):
        p=self.run_sheet('--set','XFD1048576','9','--set','D50','4','--set','C50','7','--set','D50','8','--get','C50','--get','D50','--get','XFD1048576','--add-sheet','Second','--set','B2','99','--get','B2','--save')
        self.assertEqual(p.stdout.splitlines(),['7','8','9','99'])
        self.assertLess(len(self.xml()),10000)
        self.assertEqual(self.run_sheet('--list-sheets').stdout.splitlines(),['Sheet1','Second'])
        self.assertEqual(self.run_sheet('--sheet','Second','--get','B2').stdout.strip(),'99')
    def test_repeat_split_and_opaque_preservation(self):
        rich='<t:table-cell o:value-type="string"><x:p><x:span>Keep rich</x:span></x:p></t:table-cell>'
        self.fixture('<t:table-row t:number-rows-repeated="200"><t:table-cell t:number-columns-repeated="30"/></t:table-row><t:table-row>'+rich+'</t:table-row>')
        p=self.run_sheet('--set','M100','7','--set','L100','8','--set','M101','10','--get','M99','--get','M100','--get','L100','--get','M101','--get','A201','--save')
        self.assertEqual(p.stdout.splitlines(),['','7','8','10','Keep rich'])
        self.assertIn(rich.encode(),self.xml())
        with zipfile.ZipFile(self.file) as z:
            self.assertEqual(z.read('opaque.bin'),bytes(range(256)))
            self.assertEqual(z.read('styles.xml'),b'<styles/>')
        before=self.file.read_bytes()
        self.run_sheet('--set','A201','lost','--save',ok=False)
        self.assertEqual(self.file.read_bytes(),before)
    def test_imported_formula_style_and_unknown_cache(self):
        unknown='<t:table-cell t:formula="of:=WEIBULL([.A1:.A2])" o:value-type="float" o:value="6"><x:p>6</x:p></t:table-cell>'
        self.fixture('<t:table-row><t:table-cell t:style-name="ce1" o:value-type="float" o:value="2"><x:p>2</x:p></t:table-cell><t:table-cell t:formula="of:=[.A1]*2" o:value-type="float" o:value="4"><x:p>4</x:p></t:table-cell>'+unknown+'</t:table-row><t:table-row><t:table-cell o:value-type="float" o:value="10"><x:p>10</x:p></t:table-cell></t:table-row>')
        p=self.run_sheet('--set','A1','4','--get','B1','--get','C1','--save')
        self.assertEqual(p.stdout.splitlines(),['8','~6'])
        self.assertIn('stale',p.stderr)
        self.assertIn(unknown.encode(),self.xml())
        self.assertIn(b't:style-name="ce1"',self.xml())
    def test_text_and_clear(self):
        self.run_sheet('--set','A1',"'001",'--set','B1','  a  b  ','--set','C1','café & <tea>','--save')
        self.assertEqual(self.run_sheet('--get','A1','--get','B1','--get','C1').stdout.splitlines(),['001','  a  b  ','café & <tea>'])
        self.run_sheet('--set','B1','','--save')
        self.assertEqual(self.run_sheet('--get','B1').stdout,'\n')
    def test_signed_package_refused(self):
        self.fixture('<t:table-row/>',signed=True)
        before=self.file.read_bytes()
        self.assertIn('Signed ODS',self.run_sheet('--set','A1','7','--save',ok=False).stderr)
        self.assertEqual(self.file.read_bytes(),before)
    def test_terminal_edit_undo_redo(self):
        try:
            import pexpect
        except ImportError:
            self.skipTest('pexpect not installed')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,80),env={**os.environ,'TERM':'xterm','LC_ALL':'C.UTF-8'})
        try:
            ch.expect('Oddsheet 0.9')
            ch.send('15\r'); ch.expect('Cell updated')
            ch.send('\x1b[C'); ch.expect('B1')
            ch.send('=A1*2\r'); ch.expect('Cell updated')
            ch.sendcontrol('z'); ch.expect('Oddsheet 0.9')
            ch.sendcontrol('y'); ch.expect('Oddsheet 0.9')
            ch.sendcontrol('s'); ch.expect('Saved')
            ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally:
            ch.close(force=True)
        self.assertEqual(self.run_sheet('--get','B1').stdout.strip(),'30')

    def test_grid_styles_and_value_clipboard(self):
        import pexpect
        ST='urn:oasis:names:tc:opendocument:xmlns:style:1.0'
        FO='urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0'
        src=self.fixture('<t:table-column t:style-name="co1"/><t:table-column t:number-columns-repeated="5"/><t:table-row><t:table-cell t:style-name="ce1" o:value-type="string"><x:p>Alpha</x:p></t:table-cell><t:table-cell o:value-type="float" o:value="8"><x:p>8</x:p></t:table-cell></t:table-row>')
        styles=f'<o:automatic-styles xmlns:s="{ST}" xmlns:f="{FO}"><s:style s:name="co1" s:family="table-column"><s:table-column-properties s:column-width="140pt"/></s:style><s:style s:name="ce1" s:family="table-cell"><s:text-properties f:font-weight="bold"/></s:style></o:automatic-styles>'
        src=src.replace('<o:body>',styles+'<o:body>')
        with zipfile.ZipFile(self.file) as z: members={n:z.read(n) for n in z.namelist()}
        members['content.xml']=src.encode()
        with zipfile.ZipFile(self.file,'w') as z:
            for n,data in members.items(): z.writestr(n,data)
        # The spacing assertion below assumes 7 physical points per character.
        rc=pathlib.Path(self.temp.name)/'width.rc'
        rc.write_text('column_char_points = 7\n')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env={**os.environ,'TERM':'xterm','LC_ALL':'C.UTF-8','ODDSHEET_CONFIG':str(rc)})
        try:
            ch.expect_exact('A'+' '*20+'B')
            ch.expect_exact('\x1b[0;30;47m\x1b[1mAlpha')
            ch.send('\x1b[1;2C'); ch.expect_exact('[selecting]')
            ch.sendcontrol('c'); ch.expect('Copied 1 x 2 values')
            ch.sendcontrol('g'); ch.expect('Go to cell:'); ch.send('A2\r'); ch.expect('A2')
            ch.sendcontrol('v'); ch.expect('Values pasted')
            ch.sendcontrol('z'); ch.expect('Oddsheet 0.9')
            ch.sendcontrol('y'); ch.expect('Oddsheet 0.9')
            ch.sendcontrol('s'); ch.expect('Saved')
            ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(self.run_sheet('--get','A2','--get','B2').stdout.splitlines(),['Alpha','8'])
        self.assertIn(b's:column-width="140pt"',self.xml())

    def test_cross_sheet_references(self):
        p=self.run_sheet('--set','A1','3','--set','A2','7','--add-sheet',"Other sheet's",'--set','B1','=[Sheet1.A1]*2','--set','B2','=SUM([Sheet1.A1:.A2])','--get','B1','--get','B2','--sheet','Sheet1','--set','B1',"=[$'Other sheet''s'.B2]+1",'--get','B1','--save')
        self.assertEqual(p.stdout.splitlines(),['6','10','11'])
        self.assertEqual(self.run_sheet('--get','B1').stdout.strip(),'11')
        self.assertEqual(self.run_sheet('--set','A1','5','--get','B1').stdout.strip(),'13')

    def test_comparisons_and_numeric_functions(self):
        p=self.run_sheet('--set','A1','5','--set','B1','=IF(A1>3;ROUND(3.14159;2);1/0)','--set','B2','=IF(A1<3;B2;ABS(-7))','--set','B3','=IF(A1<>5;0;IF(A1>=5;9;0))','--get','B1','--get','B2','--get','B3')
        self.assertEqual(p.stdout.splitlines(),['3.14','7','9'])

    def test_formula_clipboard(self):
        import pexpect
        self.run_sheet('--set','A1','2','--set','A2','5','--set','B1','=A1+$A$1+A$1+$A1','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect('Oddsheet 0.9'); ch.sendcontrol('g'); ch.expect('Go to cell:'); ch.send('B1\r'); ch.expect('B1')
            ch.send('\x1beo'); ch.expect('Copied 1 x 1 cells')
            ch.send('\x1b[B'); ch.expect('B2'); ch.sendcontrol('v'); ch.expect('Cells pasted')
            ch.sendcontrol('s'); ch.expect('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(self.run_sheet('--get','B2').stdout.strip(),'14')
        self.assertIn(b'osof:=[.A2]+[.$A$1]+[.A$1]+[.$A2]',self.xml())

    def test_native_column_resize(self):
        import pexpect
        self.run_sheet('--set','A1','test','--save')
        rc=pathlib.Path(self.temp.name)/'width.rc'
        rc.write_text('column_char_points = 6\n')
        env={**os.environ,'HOME':self.temp.name,'ODDSHEET_CONFIG':str(rc),'TERM':'xterm','LC_ALL':'C.UTF-8'}
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env=env)
        try:
            ch.expect('Oddsheet 0.9'); ch.sendcontrol('w'); ch.expect_exact('Set width in characters'); ch.send('\r'); ch.expect_exact('Column width (chars):'); ch.sendcontrol('u'); ch.send('25\r'); ch.expect('Column resized')
            ch.sendcontrol('w'); ch.expect_exact('Set width in characters'); ch.send('\r'); ch.expect_exact('Column width (chars):'); ch.sendcontrol('u'); ch.send('30\r'); ch.expect('Column resized')
            ch.sendcontrol('s'); ch.expect('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertIn(b'180pt',self.xml())
        self.assertEqual(self.run_sheet('--get','A1').stdout.strip(),'test')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env=env)
        try:
            ch.expect_exact('A'+' '*30+'B'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

        rc.write_text('column_char_points = 7.5\n')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env=env)
        try:
            ch.expect_exact('A'+' '*24+'B')
            ch.sendcontrol('w'); ch.expect_exact('Set width in characters'); ch.send('\r')
            ch.expect_exact('Column width (chars):'); ch.sendcontrol('u'); ch.send('25\r')
            ch.expect('Column resized'); ch.sendcontrol('s'); ch.expect('Saved')
            ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertIn(b'187.5pt',self.xml())
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env=env)
        try:
            ch.expect_exact('A'+' '*25+'B'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_menu_and_sheet_chooser(self):
        import pexpect
        self.run_sheet('--add-sheet','Expenses','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect_exact('[Expenses]'); ch.send('\x1ba'); ch.send('c'); ch.expect('Worksheet name or number:'); ch.send('Expenses\r'); ch.expect_exact('Sheet 2/2: Expenses'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_native_numeric_display(self):
        import pexpect
        source=self.fixture('<t:table-row><t:table-cell t:style-name="money" o:value-type="float" o:value="1234.5"><x:p>1234.5</x:p></t:table-cell><t:table-cell t:style-name="money" t:formula="of:=[.A1]*2" o:value-type="float" o:value="0"><x:p>0</x:p></t:table-cell></t:table-row>')
        style='urn:oasis:names:tc:opendocument:xmlns:style:1.0'
        number='urn:oasis:names:tc:opendocument:xmlns:datastyle:1.0'
        defs=f'<o:automatic-styles xmlns:s="{style}" xmlns:n="{number}"><n:currency-style s:name="dollars"><n:currency-symbol>$</n:currency-symbol><n:number n:decimal-places="2" n:min-integer-digits="1" n:grouping="true"/></n:currency-style><s:style s:name="money" s:family="table-cell" s:data-style-name="dollars"/></o:automatic-styles>'
        with zipfile.ZipFile(self.file) as z: members={i.filename:z.read(i) for i in z.infolist()}
        members['content.xml']=source.replace('<o:body>',defs+'<o:body>').encode()
        with zipfile.ZipFile(self.file,'w') as z:
            for name,data in members.items(): z.writestr(name,data)
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect_exact('$1,234.50'); ch.expect_exact('$2,469.00'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_date_range_across_sheets(self):
        self.run_sheet('--set','B4','2026-01-01','--set','B5','2026-12-31','--add-sheet','Receipts','--set','B4','2026-06-01','--set','C4','36.14','--set','D4','=IF(AND(B4>=[$Sheet1.$B$4];B4<=[$Sheet1.$B$5]);C4;0)','--set','B5','2025-12-31','--set','D5','=IF((B5>=[$Sheet1.$B$4])*(B5<=[$Sheet1.$B$5]);C4;0)','--set','D6','=SUM(D4:D5)','--save')
        p=self.run_sheet('--sheet','Receipts','--get','D4','--get','D5','--get','D6')
        self.assertEqual(p.stdout.splitlines(),['36.14','0','36.14'])
        self.assertIn(b'office:date-value="2026-06-01"',self.xml())
        self.run_sheet('--sheet','Receipts','--set','B4','2027-01-01','--save')
        self.assertEqual(self.run_sheet('--sheet','Receipts','--get','D6').stdout.strip(),'0')

    def test_calendar_and_logic_functions(self):
        p=self.run_sheet('--set','A1','2024-02-29','--set','A2','=DATE(2024;3;1)-A1','--set','A3','=YEAR(A1)*10000+MONTH(A1)*100+DAY(A1)','--set','A4','=OR(FALSE();NOT(FALSE()))','--set','A5','=DATE(1900;1;1)','--set','A6',"'2024-02-29",'--get','A2','--get','A3','--get','A4','--get','A5','--save')
        self.assertEqual(p.stdout.splitlines(),['1','20240229','1','2'])
        root=ET.fromstring(self.xml())
        self.assertEqual(root.findall('.//table:table-row',NS)[5].find('table:table-cell',NS).get('{'+OFF+'}value-type'),'string')

    def test_custom_epoch_and_imported_cache(self):
        source=self.fixture('<t:table-row><t:table-cell o:value-type="date" o:date-value="1904-01-02"><x:p>Jan 2</x:p></t:table-cell><t:table-cell t:formula="of:=[.A1]+1" o:value-type="float" o:value="2"><x:p>2</x:p></t:table-cell><t:table-cell t:formula="of:=1/0" o:value-type="float" o:value="99"><x:p>99</x:p></t:table-cell><t:table-cell o:value-type="time" o:time-value="PT12H"/><t:table-cell t:formula="of:=[.D1]*24" o:value-type="float" o:value="12"/></t:table-row>')
        with zipfile.ZipFile(self.file) as z: members={i.filename:z.read(i) for i in z.infolist()}
        members['content.xml']=source.replace('<o:spreadsheet>','<o:spreadsheet><t:calculation-settings><t:null-date t:date-value="1904-01-01"/></t:calculation-settings>').encode()
        with zipfile.ZipFile(self.file,'w') as z:
            for name,data in members.items(): z.writestr(name,data)
        p=self.run_sheet('--get','B1','--get','E1','--set','A2','1','--save')
        self.assertEqual(p.stdout.splitlines(),['2','12'])
        self.assertNotIn(b'o:value="99"',self.xml())
        self.assertIn(b'oscalc:value-type="error"',self.xml())
        self.assertNotIn('stale',p.stderr)

    def test_date_style_display(self):
        import pexpect
        source=self.fixture('<t:table-row><t:table-cell t:style-name="calendar" o:value-type="date" o:date-value="2026-01-11"><x:p>raw</x:p></t:table-cell></t:table-row>')
        defs='<o:automatic-styles xmlns:s="urn:oasis:names:tc:opendocument:xmlns:style:1.0" xmlns:n="urn:oasis:names:tc:opendocument:xmlns:datastyle:1.0"><n:date-style s:name="date"><n:month n:textual="true"/><n:text> </n:text><n:day/><n:text>, </n:text><n:year n:style="long"/></n:date-style><s:style s:name="calendar" s:family="table-cell" s:data-style-name="date"/></o:automatic-styles>'
        with zipfile.ZipFile(self.file) as z: members={i.filename:z.read(i) for i in z.infolist()}
        members['content.xml']=source.replace('<o:body>',defs+'<o:body>').encode()
        with zipfile.ZipFile(self.file,'w') as z:
            for name,data in members.items(): z.writestr(name,data)
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect_exact('Jan 11, 2026'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_infix_logic_and_blank(self):
        self.run_sheet('--set','B4','2025-12-19','--set','B5','=B4+365','--add-sheet','Receipts','--set','B4','2026-01-11','--set','C4','36.14','--set','D4','=IF(ISBLANK(E4);IF((B4>[$Sheet1.$B$4])'+(' '*240)+'AND (B4<=[$Sheet1.$B$5]);C4;0);0)','--set','E5','0','--set','F4','=ISBLANK(E4)','--set','F5','=ISBLANK(E5)','--set','F6','=1 OR 0 AND 0','--set','F7','=0 OR 1 AND 1','--set','F8','=ISBLANK(F5)','--save')
        self.assertEqual(self.run_sheet('--sheet','Receipts','--get','D4','--get','F4','--get','F5','--get','F6','--get','F7','--get','F8').stdout.splitlines(),['36.14','1','0','1','1','0'])

    def test_wrapping_and_native_row_heights(self):
        import pexpect
        ST='{urn:oasis:names:tc:opendocument:xmlns:style:1.0}'
        T='{'+TAB+'}'
        self.run_sheet('--set','A1','first second third fourth fifth','--set','A2','next row','--format','A1','wrap','--row-height','A1','3','--save')
        root=ET.fromstring(self.xml()); rows=list(root.iter(T+'table-row'))
        style=rows[0].get(T+'style-name'); defs={x.get(ST+'name'):x for x in root.iter(ST+'style')}
        props=defs[style].find(ST+'table-row-properties'); self.assertEqual(props.get(ST+'row-height'),'45pt'); self.assertEqual(props.get(ST+'use-optimal-row-height'),'false')
        self.assertIsNone(rows[1].get(T+'style-name'))
        self.run_sheet('--row-height','A1','auto','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect_exact('first second'); ch.expect_exact('third fourth'); ch.expect_exact('fifth'); ch.expect_exact('next row')
            ch.send('\x1bm'); ch.send('h'); ch.expect_exact('Set height in lines'); ch.send('\x1b[B\r'); ch.expect_exact('Row height (auto or lines):'); ch.sendcontrol('u'); ch.send('2\r'); ch.expect_exact('Row resized'); ch.sendcontrol('z'); ch.sendcontrol('y'); ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        root=ET.fromstring(self.xml()); style=next(root.iter(T+'table-row')).get(T+'style-name'); defs={x.get(ST+'name'):x for x in root.iter(ST+'style')}
        props=defs[style].find(ST+'table-row-properties'); self.assertEqual(props.get(ST+'row-height'),'30pt'); self.assertEqual(props.get(ST+'use-optimal-row-height'),'false')

    def test_multiline_import_and_sparse_row_resize(self):
        ST='{urn:oasis:names:tc:opendocument:xmlns:style:1.0}'; T='{'+TAB+'}'
        source=self.fixture('<t:table-row><t:table-cell o:value-type="string"><x:p>one<x:line-break/>two</x:p><x:p>three</x:p></t:table-cell></t:table-row><t:table-row t:number-rows-repeated="1000000" t:style-name="ro"><t:table-cell/></t:table-row>')
        defs='<o:automatic-styles xmlns:s="'+ST[1:-1]+'"><s:style s:name="ro" s:family="table-row"><s:table-row-properties s:use-optimal-row-height="true"/></s:style></o:automatic-styles>'
        with zipfile.ZipFile(self.file) as z: members={i.filename:z.read(i) for i in z.infolist()}
        members['content.xml']=source.replace('<o:body>',defs+'<o:body>').encode()
        with zipfile.ZipFile(self.file,'w') as z:
            for name,data in members.items(): z.writestr(name,data)
        self.assertEqual(self.run_sheet('--get','A1').stdout,'one\ntwo\nthree\n')
        self.run_sheet('--row-height','A500000','4','--save')
        root=ET.fromstring(self.xml()); rows=list(root.iter(T+'table-row')); self.assertEqual(len(rows),4)
        self.assertEqual(sum(int(x.get(T+'number-rows-repeated','1')) for x in rows),1000001)
        self.assertEqual(rows[1].get(T+'style-name'),'ro'); self.assertEqual(rows[3].get(T+'style-name'),'ro')
        style=rows[2].get(T+'style-name'); props=next(x for x in root.iter(ST+'style') if x.get(ST+'name')==style).find(ST+'table-row-properties')
        self.assertEqual(props.get(ST+'row-height'),'60pt'); self.assertEqual(props.get(ST+'use-optimal-row-height'),'false')
        self.assertEqual(self.run_sheet('--get','A1').stdout,'one\ntwo\nthree\n')

    def test_named_styles_and_inheritance(self):
        import pexpect
        ST='{urn:oasis:names:tc:opendocument:xmlns:style:1.0}'; FO='{urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0}'
        self.run_sheet('--new-style','Money','-','--edit-style','Money','currency=2','--new-style','Child','Money','--edit-style','Child','bold','--set','A1','1234.5','--set','B1','=A1*2','--format','A1:B1','style=Child','--format','B1','fg=#FF0000','--save')
        self.assertEqual(self.run_sheet('--list-named-styles').stdout.splitlines(),['Money','Child'])
        with zipfile.ZipFile(self.file) as z: root=ET.fromstring(z.read('styles.xml'))
        common=root.find('{'+OFF+'}styles'); names={x.get(ST+'name'):x for x in common.findall(ST+'style')}
        self.assertEqual(names['Child'].get(ST+'parent-style-name'),'Money'); self.assertEqual(names['Child'].find(ST+'text-properties').get(FO+'font-weight'),'bold')
        self.assertIsNotNone(names['Money'].get(ST+'data-style-name'))
        before=self.file.read_bytes(); self.run_sheet('--new-style','Bad','Missing','--save',ok=False); self.assertEqual(self.file.read_bytes(),before)
        self.run_sheet('--edit-style','Money','currency=1','--save')
        self.assertEqual(self.run_sheet('--get','B1').stdout.strip(),'2469')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect_exact('$1,234.5'); ch.expect_exact('$2,469.0'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_font_properties_native_and_validation(self):
        ST='{urn:oasis:names:tc:opendocument:xmlns:style:1.0}'
        FO='{urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0}'
        self.run_sheet('--new-style','Heading','-','--edit-style','Heading','font=Liberation Serif',
                       '--edit-style','Heading','size=14pt','--edit-style','Heading','bold',
                       '--set','A1','Hello','--format','A1','style=Heading',
                       '--format','A1','font=Courier New','--format','A1','size=12pt',
                       '--format','A1','italic','--save')
        with zipfile.ZipFile(self.file) as z:
            root=ET.fromstring(z.read('content.xml'))
            styles=ET.fromstring(z.read('styles.xml'))
        heading=next(x for x in styles.iter(ST+'style') if x.get(ST+'name')=='Heading')
        self.assertEqual(heading.find(ST+'text-properties').get(FO+'font-family'),'Liberation Serif')
        self.assertEqual(heading.find(ST+'text-properties').get(FO+'font-size'),'14pt')
        self.assertEqual(heading.find(ST+'text-properties').get(FO+'font-weight'),'bold')
        cell=next(root.iter('{'+TAB+'}table-cell'))
        style=next(x for x in root.iter(ST+'style') if x.get(ST+'name')==cell.get('{'+TAB+'}style-name'))
        props=style.find(ST+'text-properties')
        self.assertEqual(style.get(ST+'parent-style-name'),'Heading')
        self.assertEqual(props.get(FO+'font-family'),'Courier New')
        self.assertEqual(props.get(FO+'font-size'),'12pt')
        self.assertEqual(props.get(FO+'font-style'),'italic')
        before=self.file.read_bytes()
        self.run_sheet('--format','A1','size=-1pt','--save',ok=False)
        self.assertEqual(self.file.read_bytes(),before)

    def test_cell_properties_staging_and_cancel(self):
        import pexpect
        self.run_sheet('--set','A1','Hello','--save')
        before=self.file.read_bytes()
        env={**os.environ,'HOME':self.temp.name,'TERM':'xterm'}
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env=env)
        try:
            ch.expect_exact('Hello')
            ch.send('\x1bp'); ch.expect_exact('Cell Properties')
            ch.send('\x1b[B'*4+'\r'); ch.expect_exact('Set explicit value'); ch.send('\r\r')
            ch.expect_exact('Cell Properties'); ch.send('\x1b')
            ch.expect_exact('Hello'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(self.file.read_bytes(),before)
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env=env)
        try:
            ch.expect_exact('Hello'); ch.send('\x1bp'); ch.expect_exact('Cell Properties')
            ch.send('\x1b[B'*4+'\r'); ch.expect_exact('Set explicit value'); ch.send('\r\r')
            ch.expect_exact('Cell Properties'); ch.send('\x1b[B\r'); ch.expect_exact('Set explicit value'); ch.send('\r\r')
            ch.expect_exact('Cell Properties'); ch.send('\x1b[F\x1b[A\r'); ch.expect_exact('Cell formatting applied')
            ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        ST='{urn:oasis:names:tc:opendocument:xmlns:style:1.0}'
        FO='{urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0}'
        root=ET.fromstring(self.xml()); cell=next(root.iter('{'+TAB+'}table-cell'))
        style=next(x for x in root.iter(ST+'style') if x.get(ST+'name')==cell.get('{'+TAB+'}style-name'))
        props=style.find(ST+'text-properties')
        self.assertEqual(props.get(FO+'font-weight'),'bold')
        self.assertEqual(props.get(FO+'font-style'),'italic')

    def test_named_style_terminal_undo_and_save(self):
        import pexpect
        ST='{urn:oasis:names:tc:opendocument:xmlns:style:1.0}'
        self.run_sheet('--set','A1','1234.5','--new-style','Money','-','--edit-style','Money','currency=2','--format','A1','style=Money','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect_exact('$1,234.50'); ch.send('\x1bm'); ch.send('n'); ch.expect_exact('Manage named cell styles'); ch.send('e'); ch.expect_exact('Named style properties'); ch.send('\x1b[F'); ch.send('\x1b[A'*2+'\r'); ch.expect_exact('Set explicit value'); ch.send('\r'); ch.expect_exact('Number format - category'); ch.send('\x1b[B\r'); ch.expect_exact('Number format - decimal places'); ch.send('\x1b[A\r'); ch.expect_exact('Named style properties'); ch.send('\x1b[F\x1b[A\r'); ch.expect_exact('Named style updated'); ch.send('\x1b'); ch.expect_exact('Style: Money'); ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.sendcontrol('z'); ch.expect_exact('$1,234.50'); ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.sendcontrol('y'); ch.expect_exact('$1,234.5'); ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        with zipfile.ZipFile(self.file) as z: root=ET.fromstring(z.read('styles.xml'))
        name=next(x for x in root.iter(ST+'style') if x.get(ST+'name')=='Money').get(ST+'data-style-name')
        style=next(x for x in root.iter() if x.get(ST+'name')==name); NUM='{urn:oasis:names:tc:opendocument:xmlns:datastyle:1.0}'
        self.assertEqual(style.find(NUM+'number').get(NUM+'decimal-places'),'1')

    def test_style_picker_and_duplicate(self):
        import pexpect
        ST='{urn:oasis:names:tc:opendocument:xmlns:style:1.0}'
        self.run_sheet('--set','A1','12','--new-style','Money','-','--edit-style','Money','currency=2','--format','A1','style=Money','--format','A1','bold','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect_exact('Style: Money + direct')
            ch.send('\x1bm'); ch.send('n'); ch.expect_exact('Manage named cell styles')
            ch.send('d')
            ch.expect_exact('New style name:'); ch.send('CopyMoney\r'); ch.expect_exact('Named style updated')
            ch.send('\x1b'); ch.expect_exact('Style: Money + direct'); ch.send('\x1bm'); ch.send('s'); ch.expect_exact('Cell Style - choose named style'); ch.send('\x1b[B\r')
            ch.expect_exact('Style: CopyMoney'); ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        with zipfile.ZipFile(self.file) as z: root=ET.fromstring(z.read('styles.xml'))
        styles={x.get(ST+'name'):x for x in root.iter(ST+'style')}
        self.assertEqual(styles['Money'].get(ST+'data-style-name'),styles['CopyMoney'].get(ST+'data-style-name'))
        self.assertEqual(next(ET.fromstring(self.xml()).iter('{'+TAB+'}table-cell')).get('{'+TAB+'}style-name'),'CopyMoney')

    def test_individual_inheritance_reset(self):
        ST='{urn:oasis:names:tc:opendocument:xmlns:style:1.0}'
        FO='{urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0}'
        self.run_sheet('--new-style','Parent','-','--edit-style','Parent','bold',
                       '--edit-style','Parent','currency=2','--new-style','Child','Parent',
                       '--edit-style','Child','normal','--set','A1','12','--set','B1','13',
                       '--format','A1:B1','style=Child','--format','A1:B1','normal',
                       '--format','A1:B1','italic','--format','A1:B1','general',
                       '--format','A1','inherit=weight','--format','A1','inherit=number',
                       '--edit-style','Child','inherit=weight','--save')
        root=ET.fromstring(self.xml())
        cells=list(root.iter('{'+TAB+'}table-cell'))
        styles={x.get(ST+'name'):x for x in root.iter(ST+'style')}
        a,b=[styles[x.get('{'+TAB+'}style-name')] for x in cells[:2]]
        self.assertIsNone(a.find(ST+'text-properties').get(FO+'font-weight'))
        self.assertEqual(a.find(ST+'text-properties').get(FO+'font-style'),'italic')
        self.assertIsNone(a.get(ST+'data-style-name'))
        self.assertEqual(b.find(ST+'text-properties').get(FO+'font-weight'),'normal')
        self.assertIsNotNone(b.get(ST+'data-style-name'))
        with zipfile.ZipFile(self.file) as z: named=ET.fromstring(z.read('styles.xml'))
        child=next(x for x in named.iter(ST+'style') if x.get(ST+'name')=='Child')
        self.assertIsNone(child.find(ST+'text-properties').get(FO+'font-weight'))
        self.assertEqual(child.get(ST+'parent-style-name'),'Parent')

    def test_inheritance_picker_sources_and_reset(self):
        import pexpect
        self.run_sheet('--new-style','Parent','-','--edit-style','Parent','bold',
                       '--edit-style','Parent','currency=2','--set','A1','12',
                       '--format','A1','style=Parent','--format','A1','normal','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),
                         env={**os.environ,'HOME':self.temp.name,'TERM':'xterm'})
        try:
            ch.expect_exact('$12.00'); ch.send('\x1bp'); ch.expect_exact('Cell Properties')
            ch.expect(r'Weight +\[override\] normal')
            ch.expect_exact('[inherited: Parent] Currency (2 dp)')
            ch.send('\x1b[B'*4+'\r'); ch.expect_exact('Inherit (remove local override)')
            ch.send('\x1b[B\r'); ch.expect_exact('[inherit -> inherited: Parent] bold')
            ch.send('\x1b[F\x1b[A\r'); ch.expect_exact('Cell formatting applied')
            ch.send('\x1bp'); ch.expect_exact('[inherited: Parent] bold')
            ch.send('\x1b'); ch.expect_exact('Style: Parent'); ch.sendcontrol('s'); ch.expect_exact('Saved')
            ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_mixed_properties_preview(self):
        import pexpect
        self.run_sheet('--new-style','Parent','-','--edit-style','Parent','bold',
                       '--set','A1','One','--set','B1','Two',
                       '--format','A1:B1','style=Parent','--format','A1','normal','--save')
        before=self.file.read_bytes()
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),
                         env={**os.environ,'HOME':self.temp.name,'TERM':'xterm'})
        try:
            ch.expect_exact('Sheet 1/1'); ch.sendcontrol('k'); ch.send('\x1b[C'); ch.expect_exact('B1')
            ch.send('\x1bp'); ch.expect_exact('Cell Properties - selection')
            ch.expect_exact('[mixed] (mixed values)')
            ch.send('\x1b[B'*4+'\r'); ch.expect_exact('Inherit (remove local override)')
            ch.send('\x1b[B\r'); ch.expect_exact('[inherit -> inherited: Parent] bold')
            ch.send('\x1b'); ch.expect_exact('Sheet 1/1'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(self.file.read_bytes(),before)

    def test_general_format_preserves_other_properties(self):
        import pexpect
        ST='{urn:oasis:names:tc:opendocument:xmlns:style:1.0}'
        NUM='{urn:oasis:names:tc:opendocument:xmlns:datastyle:1.0}'
        self.run_sheet('--set','A1','1234.567','--new-style','Money','-', '--edit-style','Money','currency=2', '--format','A1','style=Money','--format','A1','bold','--format','A1','general','--save')
        root=ET.fromstring(self.xml())
        cell=next(root.iter('{'+TAB+'}table-cell'))
        style=next(x for x in root.iter(ST+'style') if x.get(ST+'name')==cell.get('{'+TAB+'}style-name'))
        self.assertEqual(style.get(ST+'parent-style-name'),'Money')
        self.assertEqual(style.find(ST+'text-properties').get('{urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0}font-weight'),'bold')
        data=next(x for x in root.iter(NUM+'number-style') if x.get(ST+'name')==style.get(ST+'data-style-name'))
        self.assertIsNone(data.find(NUM+'number').get(NUM+'decimal-places'))
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect_exact('1234.567'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_visual_span_selection(self):
        import pexpect
        self.run_sheet('--set','A1','abcdef','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect_exact('abcdef'); ch.send('\x1bm'); ch.send('t'); ch.expect_exact('Format text span - select characters')
            ch.send('\x1b[C \x1b[C\x1b[C'); ch.expect_exact('Characters 2-4 of 6'); ch.send('\r'); ch.expect_exact('Format characters 2-4'); ch.send('\r'); ch.expect_exact('Text span formatted'); ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        root=ET.fromstring(self.xml())
        self.assertIn('bcd',[x.text for x in root.iter('{'+TXT+'}span')])

    def test_mouse_tabs_and_sheet_positions(self):
        import pexpect
        self.run_sheet('--set','A1','first','--add-sheet','Expenses','--set','A1','second','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env={**os.environ,'TERM':'xterm'})
        try:
            ch.expect_exact('[Expenses]'); ch.send('\x1b[<0;24;6M'); ch.expect_exact('B2'); ch.send('\x1b[<0;24;6m'); ch.expect_exact('[Expenses]')
            # Active tab: " Sheet 1/2: Sheet1 ", then " [Expenses]".
            ch.send('\x1b[<0;23;23M'); ch.expect_exact('Sheet 2/2: Expenses'); ch.send('\x1b[<0;23;23m'); ch.expect_exact('[Sheet1]')
            ch.send('\x1b[5~'); ch.expect_exact('B2'); ch.expect_exact('Sheet 1/2: Sheet1')
            ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_fill_down_formula_and_format(self):
        import pexpect
        self.run_sheet('--set','A1','10','--set','A2','20','--set','A3','30','--set','B1','=A1*2','--format','B1','currency=2','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect_exact('$20.00'); ch.sendcontrol('g'); ch.expect_exact('Go to cell:'); ch.send('B1\r'); ch.expect_exact('B1')
            ch.sendcontrol('k'); ch.send('\x1b[B'*2); ch.expect_exact('B3'); ch.send('\x1be'); ch.send('i'); ch.expect_exact('Range filled')
            ch.sendcontrol('z'); ch.expect_exact('Oddsheet 0.9'); ch.sendcontrol('y'); ch.expect_exact('$60.00'); ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(self.run_sheet('--get','B2','--get','B3').stdout.splitlines(),['40','60'])

    def test_find_sparse_repeated_text(self):
        import pexpect
        self.run_sheet('--set','A1','needle','--set','C500000','needle again','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect_exact('Sheet 1/1'); ch.sendcontrol('f'); ch.expect_exact('Find text:'); ch.send('needle\r'); ch.expect_exact('Cell text - case sensitive'); ch.send('\r'); ch.expect_exact('C500000'); ch.expect_exact('Text found')
            ch.send('\x1bj'); ch.expect_exact('A1'); ch.expect_exact('Text found'); ch.send('\x1bev'); ch.expect_exact('C500000'); ch.expect_exact('Text found'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_freeze_panes_and_mouse_drag(self):
        import pexpect
        self.run_sheet('--set','A1','FrozenTitle','--set','A50','FrozenCol','--set','Z50','FarCell','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100),env={**os.environ,'TERM':'xterm'})
        try:
            ch.expect_exact('FrozenTitle'); ch.sendcontrol('g'); ch.expect_exact('Go to cell:'); ch.send('B2\r'); ch.expect_exact('B2'); ch.send('\x1bvz'); ch.expect_exact('Frozen rows above')
            ch.sendcontrol('g'); ch.expect_exact('Go to cell:'); ch.send('Z50\r'); ch.expect_exact('Z50'); ch.expect_exact('FrozenTitle'); ch.expect_exact('FrozenCol'); ch.expect_exact('FarCell'); ch.expect_exact('Sheet 1/1')
            ch.send('\x1bvu'); ch.expect_exact('Panes unfrozen')
            ch.sendcontrol('g'); ch.expect_exact('Go to cell:'); ch.send('A1\r'); ch.expect_exact('FrozenTitle'); ch.expect_exact('Sheet 1/1'); ch.send('\x1b[<0;9;5M\x1b[<32;24;6M\x1b[<0;24;6m'); ch.expect_exact('[selecting]'); ch.sendcontrol('c'); ch.expect_exact('Copied 2 x 2 values'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)

    def test_find_replace_plain_text(self):
        import pexpect
        self.run_sheet('--set','A1','old old','--set','B1','42','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect_exact('Sheet 1/1'); ch.sendcontrol('f'); ch.expect_exact('Find text:'); ch.send('old\r'); ch.expect_exact('Cell text - case sensitive'); ch.send('\r'); ch.expect_exact('Text found')
            ch.send('\x1bee'); ch.expect_exact('Replace text with:'); ch.send('new\r'); ch.expect_exact('Current cell only'); ch.send('\r'); ch.expect_exact('Text replaced')
            ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(self.run_sheet('--get','A1','--get','B1').stdout.splitlines(),['new new','42'])

    def test_pl16_function_browser(self):
        import pexpect
        self.run_sheet('--set','A1','2','--set','A2','3','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect_exact('Sheet 1/1'); ch.send('\x1b[C'); ch.expect_exact('B1')
            ch.send('='); ch.send('\x1bOP'); ch.expect_exact('Function name prefix'); ch.send('SUM\r')
            ch.expect_exact('SUM('); ch.send('\r'); ch.send('A1:A2\r'); ch.expect_exact('Cell updated')
            ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(self.run_sheet('--get','B1').stdout.strip(),'5')

    def test_pl16_csv_preview(self):
        import pexpect
        self.run_sheet('--set','A1','keep','--save')
        src=pathlib.Path(self.temp.name)/'data.csv'
        src.write_text('Name;Value\n"alpha;beta";12\n"two\nlines";3\n')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,110))
        try:
            ch.expect_exact('Sheet 1/1'); ch.send('\x1bfi'); ch.expect_exact('CSV input path'); ch.send(str(src)+'\r')
            ch.expect_exact('Semicolon'); ch.send('\x1b[B\r')
            ch.expect_exact('CSV preview: semicolon'); ch.expect_exact('alpha;beta'); ch.expect_exact('two lines')
            ch.send('\r'); ch.expect_exact('New worksheet name'); ch.send('\r'); ch.expect_exact('Imported 3 CSV records')
            ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(self.run_sheet('--sheet','Imported','--get','A2','--get','B2').stdout.splitlines(),['alpha;beta','12'])

    def test_pl16_replace_all(self):
        import pexpect
        self.run_sheet('--set','A1','OLD old','--set','B1','Old','--set','C1','=1+2','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect_exact('Sheet 1/1'); ch.sendcontrol('f'); ch.expect_exact('Find text:'); ch.send('old\r')
            ch.expect_exact('Cell text - ignore case'); ch.send('\x1b[B\r'); ch.expect_exact('Text found')
            ch.send('\x1bee'); ch.expect_exact('Replace text with:'); ch.send('new\r'); ch.expect_exact('All matches in search scope'); ch.send('\x1b[B\r')
            ch.expect_exact('Replace text in 2 cells?'); ch.send('o'); ch.expect_exact('Text replaced in 2 cells')
            ch.sendcontrol('z'); ch.expect_exact('OLD old'); ch.sendcontrol('y'); ch.expect_exact('new new')
            ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(self.run_sheet('--get','A1','--get','B1','--get','C1').stdout.splitlines(),['new new','new','3'])

    def test_pl16_column_autosize(self):
        import pexpect
        self.run_sheet('--set','A1','abcdefghijklmnopqrst','--set','A500000','short','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect_exact('Sheet 1/1'); ch.sendcontrol('w'); ch.expect_exact('Fit to displayed cell contents'); ch.send('\x1b[B\r'); ch.expect_exact('Column width (chars):'); ch.send('\r'); ch.expect_exact('Column resized')
            ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertIn(b'126pt',self.xml())

    def test_pl16_page_setup_dialog(self):
        import pexpect
        self.run_sheet('--set','A1','print','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect_exact('Sheet 1/1'); ch.send('\x1bfg'); ch.expect_exact('Page setup (changes pending)')
            ch.send('\x1b[B\r'); ch.expect_exact('Paper size'); ch.send('\x1b[B\x1b[B\r')
            ch.expect_exact('Paper size: a4'); ch.send('\x1b[B\r'); ch.expect_exact('Landscape'); ch.send('\x1b[B\r')
            ch.expect_exact('Orientation: landscape'); ch.send('\x1b[B'*4+'\r'); ch.expect_exact('Page setup updated')
            ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        with zipfile.ZipFile(self.file) as z:
            styles=z.read('styles.xml')
        self.assertIn(b'landscape',styles)
        self.assertIn(b'841.89',styles)

    def test_pl16_selection_search_replace(self):
        import pexpect
        self.run_sheet('--set','A1','old','--set','A2','old','--set','A3','old','--save')
        ch=pexpect.spawn(str(EXE),[str(self.file)],encoding='utf-8',timeout=5,dimensions=(24,100))
        try:
            ch.expect_exact('Sheet 1/1'); ch.sendcontrol('k'); ch.send('\x1b[B'); ch.expect_exact('A2')
            ch.sendcontrol('f'); ch.expect_exact('Find text:'); ch.send('old\r'); ch.expect_exact('Cell text - case sensitive'); ch.send('\r')
            ch.expect_exact('Selected range'); ch.send('\r'); ch.expect_exact('Text found')
            ch.send('\x1bee'); ch.expect_exact('Replace text with:'); ch.send('new\r'); ch.expect_exact('All matches in search scope'); ch.send('\x1b[B\r')
            ch.expect_exact('Replace text in 2 cells?'); ch.send('o'); ch.expect_exact('Text replaced in 2 cells')
            ch.sendcontrol('s'); ch.expect_exact('Saved'); ch.send('\x1bq'); ch.expect(pexpect.EOF)
        finally: ch.close(force=True)
        self.assertEqual(self.run_sheet('--get','A1','--get','A2','--get','A3').stdout.splitlines(),['new','new','old'])

if __name__=='__main__': unittest.main(verbosity=2)
