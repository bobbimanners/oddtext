CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
CSTD ?= -std=gnu89
CPPFLAGS ?=
INCLUDES = -I. -I../common
LDFLAGS ?=
LDLIBS ?=
OBJ = columns.o fields.o numbering.o main.o util.o document.o package.o editor.o format.o tree.o structure.o table.o ui.o filelist.o recovery.o postscript.o print.o psimage.o export.o diagnostics.o spell.o tabs.o clipboard.o tableclip.o imageedit.o buffer.o xmltree.o xmlparse.o zip.o printcmd.o appearance.o suite.o officeclip.o
PREFIX ?= /usr/local
all: oddtext
oddtext: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)
%.o: %.c ../common/appearance.h ../common/suite.h ../common/bytebuf.h oddtext.h ui.h filelist.h ../common/odf.h ../common/keys.h ../common/odfzip.h
	$(CC) $(CPPFLAGS) $(INCLUDES) $(CFLAGS) $(CSTD) -c -o $@ $<
buffer.o xmltree.o xmlparse.o zip.o printcmd.o appearance.o suite.o officeclip.o: %.o: ../common/%.c ../common/appearance.h ../common/suite.h ../common/bytebuf.h ../common/odf.h ../common/odfzip.h
	$(CC) $(CPPFLAGS) $(INCLUDES) $(CFLAGS) $(CSTD) -c -o $@ $<
numbering.o editor.o postscript.o package.o: numbering.h
columns.o editor.o postscript.o: columns.h
fields.o editor.o document.o postscript.o export.o package.o: fields.h
postscript.o: psmetrics.h psimage.h imageedit.h
psimage.o: psimage.h
imageedit.o editor.o: imageedit.h psimage.h
spell.o editor.o: spell.h
clipboard.o editor.o ui.o officeclip.o: ../common/officeclip.h
clipboard.o editor.o: clipboard.h
tableclip.o editor.o: tableclip.h
tabs.o editor.o document.o format.o tree.o postscript.o: tabs.h
tests/xml_probe: tests/xml_probe.c $(filter-out main.o,$(OBJ))
	$(CC) $(CPPFLAGS) $(INCLUDES) $(CFLAGS) $(CSTD) $(LDFLAGS) -o $@ $^ $(LDLIBS)
tests/style_cache_probe: tests/style_cache_probe.c $(filter-out main.o,$(OBJ))
	$(CC) $(CPPFLAGS) $(INCLUDES) $(CFLAGS) $(CSTD) $(LDFLAGS) -o $@ $^ $(LDLIBS)
test: oddtext tests/xml_probe tests/style_cache_probe
	./tests/style_cache_probe
	ODDTEXT_NOSTYLECACHE=1 ./tests/style_cache_probe
	python3 tests/test_navigation_cache.py
	python3 tests/test_xmlparse.py
	python3 tests/test_oddtext.py
test-interop: oddtext
	python3 tests/test_interoperability.py
install: oddtext
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 oddtext $(DESTDIR)$(PREFIX)/bin/oddtext
clean:
	rm -f $(OBJ) oddtext tests/xml_probe tests/style_cache_probe
.PHONY: all test test-interop install clean
