/*
 * Host tests for PdfWriter and FontFile: the deflate encoder is checked by
 * inflating its output again (a small fixed-Huffman inflater is included
 * here, so no zlib is needed); documents are written and their
 * cross-reference tables, streams, fonts, bookmarks and links checked; and
 * a small TrueType font made here is read and cut down. A real TrueType
 * font, when one of a few usual ones is on the host, is cut down too.
 *
 *   tests/run.sh
 *
 * Plain C++98 like the code it tests.
 */

#include "../FontFile.h"
#include "../PdfWriter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


static int sFailures = 0;
static int sChecks = 0;


static void
check(const char* name, bool ok)
{
	sChecks++;
	if (ok)
		return;
	sFailures++;
	fprintf(stderr, "FAIL %s\n", name);
}


// #pragma mark - inflate (fixed Huffman blocks only)


class BitReader {
public:
	BitReader(const unsigned char* data, size_t length)
		: fData(data), fLength(length), fPosition(0), fBit(0) {}

	bool Get(int count, unsigned int& value)
	{
		value = 0;
		for (int i = 0; i < count; i++) {
			if (fPosition >= fLength)
				return false;
			value |= ((fData[fPosition] >> fBit) & 1) << i;
			if (++fBit == 8) {
				fBit = 0;
				fPosition++;
			}
		}
		return true;
	}

	// One Huffman-coded bit at a time, most significant first.
	bool GetCodeBit(unsigned int& code)
	{
		unsigned int bit;
		if (!Get(1, bit))
			return false;
		code = (code << 1) | bit;
		return true;
	}

	size_t BytePosition() const { return fPosition + (fBit > 0 ? 1 : 0); }

private:
	const unsigned char*	fData;
	size_t					fLength;
	size_t					fPosition;
	int						fBit;
};


static bool
fixed_symbol(BitReader& bits, int& symbol)
{
	unsigned int code = 0;
	for (int i = 0; i < 7; i++) {
		if (!bits.GetCodeBit(code))
			return false;
	}
	if (code <= 0x17) {
		symbol = 256 + code;
		return true;
	}
	if (!bits.GetCodeBit(code))
		return false;
	if (code >= 0x30 && code <= 0xbf) {
		symbol = code - 0x30;
		return true;
	}
	if (code >= 0xc0 && code <= 0xc7) {
		symbol = 280 + code - 0xc0;
		return true;
	}
	if (!bits.GetCodeBit(code))
		return false;
	if (code >= 0x190 && code <= 0x1ff) {
		symbol = 144 + code - 0x190;
		return true;
	}
	return false;
}


static bool
inflate_fixed(const unsigned char* data, size_t length, MdBuffer& out)
{
	static const int kLengthBase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13,
		15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163,
		195, 227, 258 };
	static const int kLengthExtra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1,
		2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
	static const int kDistanceBase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25,
		33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073,
		4097, 6145, 8193, 12289, 16385, 24577 };
	static const int kDistanceExtra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4,
		4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

	if (length < 6 || data[0] != 0x78 || ((data[0] << 8) | data[1]) % 31 != 0)
		return false;
	BitReader bits(data + 2, length - 2);
	unsigned int final, type;
	do {
		if (!bits.Get(1, final) || !bits.Get(2, type) || type != 1)
			return false;
		for (;;) {
			int symbol;
			if (!fixed_symbol(bits, symbol))
				return false;
			if (symbol < 256) {
				out.Append((char)symbol);
				continue;
			}
			if (symbol == 256)
				break;
			symbol -= 257;
			if (symbol >= 29)
				return false;
			unsigned int extra;
			if (!bits.Get(kLengthExtra[symbol], extra))
				return false;
			int count = kLengthBase[symbol] + extra;
			unsigned int code = 0;
			for (int i = 0; i < 5; i++) {
				if (!bits.GetCodeBit(code))
					return false;
			}
			if (code >= 30 || !bits.Get(kDistanceExtra[code], extra))
				return false;
			size_t distance = kDistanceBase[code] + extra;
			if (distance > out.Length())
				return false;
			for (int i = 0; i < count; i++)
				out.Append(out.String()[out.Length() - distance]);
		}
	} while (!final);

	size_t end = 2 + bits.BytePosition();
	if (end + 4 != length)
		return false;
	unsigned long a = 1, b = 0;
	for (size_t i = 0; i < out.Length(); i++) {
		a = (a + (unsigned char)out.String()[i]) % 65521;
		b = (b + a) % 65521;
	}
	unsigned long adler = ((unsigned long)data[end] << 24)
		| ((unsigned long)data[end + 1] << 16)
		| ((unsigned long)data[end + 2] << 8) | data[end + 3];
	return adler == ((b << 16) | a);
}


static void
check_round_trip(const char* name, const char* data, size_t length)
{
	MdBuffer packed;
	pdf_deflate(data, length, packed);
	MdBuffer unpacked;
	bool ok = inflate_fixed((const unsigned char*)packed.String(),
		packed.Length(), unpacked);
	check(name, ok && unpacked.Length() == length
		&& memcmp(unpacked.String(), data, length) == 0);
}


static void
test_deflate()
{
	check_round_trip("deflate empty", "", 0);
	check_round_trip("deflate one byte", "x", 1);
	const char* text = "0 0 m 100 0 l 100 100 l h 0 0 m 100 0 l 100 100 l h";
	check_round_trip("deflate repeats", text, strlen(text));

	// Long runs (matches of 258, overlapping copies), all byte values,
	// and noise that leaves little to match.
	MdBuffer data;
	for (int i = 0; i < 70000; i++)
		data.Append('a');
	for (int i = 0; i < 256 * 40; i++)
		data.Append((char)(i * 7));
	unsigned long seed = 12345;
	for (int i = 0; i < 100000; i++) {
		seed = seed * 1103515245 + 12345;
		data.Append((char)(seed >> 16));
	}
	for (int i = 0; i < 2000; i++) {
		data.Append("glyph ");
		data.AppendInt(i % 97);
		data.Append('\n');
	}
	check_round_trip("deflate mixed 180K", data.String(), data.Length());

	MdBuffer packed;
	MdBuffer runs;
	for (int i = 0; i < 50000; i++)
		runs.Append("ab");
	pdf_deflate(runs.String(), runs.Length(), packed);
	check("deflate compresses", packed.Length() < runs.Length() / 50);
}


static void
check_number(double value, int decimals, const char* expected)
{
	MdBuffer out;
	pdf_number(out, value, decimals);
	char name[64];
	snprintf(name, sizeof(name), "number %s", expected);
	check(name, strcmp(out.String(), expected) == 0);
	if (strcmp(out.String(), expected) != 0)
		fprintf(stderr, "  got %s\n", out.String());
}


static void
test_numbers()
{
	check_number(0, 2, "0");
	check_number(1.5, 2, "1.5");
	check_number(-1.5, 2, "-1.5");
	check_number(595.276, 2, "595.28");
	check_number(841.89, 2, "841.89");
	check_number(0.001, 2, "0");
	check_number(-0.001, 2, "0");
	check_number(12.999, 2, "13");
	check_number(0.05, 2, "0.05");
	check_number(1234.4, 0, "1234");
	check_number(-0.6, 0, "-1");
	check_number(0.955, 3, "0.955");
}


// strstr over binary data: the compressed streams contain NUL bytes.
static const char* sEnd = NULL;

static const char*
find(const char* text, const char* what)
{
	size_t length = strlen(what);
	for (const char* p = text; p + length <= sEnd; p++) {
		if (memcmp(p, what, length) == 0)
			return p;
	}
	return NULL;
}


// The offset the xref table gives an object, and that the object is there.
static bool
check_xref(const char* pdf, size_t length)
{
	const char* start = find(pdf, "startxref\n");
	if (start == NULL)
		return false;
	long xref = atol(start + 10);
	if (xref <= 0 || (size_t)xref >= length
		|| strncmp(pdf + xref, "xref\n0 ", 7) != 0) {
		return false;
	}
	int count = atoi(pdf + xref + 7);
	const char* entries = strchr(pdf + xref + 7, '\n') + 1;
	for (int i = 1; i < count; i++) {
		const char* entry = entries + 20 * i;
		long offset = atol(entry);
		char expected[32];
		snprintf(expected, sizeof(expected), "%d 0 obj\n", i);
		if (offset <= 0 || (size_t)offset >= length
			|| strncmp(pdf + offset, expected, strlen(expected)) != 0) {
			return false;
		}
	}
	return true;
}


// Every stream's /Length matches what is between stream and endstream,
// and every compressed one inflates.
static bool
check_streams(const char* pdf, size_t length, int& count)
{
	count = 0;
	const char* p = pdf;
	while ((p = find(p, ">>\nstream\n")) != NULL) {
		const char* dictionary = p;
		while (dictionary > pdf && strncmp(dictionary, " obj\n<<", 7) != 0)
			dictionary--;
		const char* lengthKey = find(dictionary, "/Length ");
		if (lengthKey == NULL || lengthKey > p)
			return false;
		long streamLength = atol(lengthKey + 8);
		const char* data = p + 10;
		if (data + streamLength + 10 > pdf + length
			|| strncmp(data + streamLength, "\nendstream", 10) != 0) {
			return false;
		}
		const char* filter = find(dictionary, "/FlateDecode");
		if (filter != NULL && filter < p) {
			MdBuffer unpacked;
			if (!inflate_fixed((const unsigned char*)data, streamLength,
					unpacked)) {
				return false;
			}
		}
		count++;
		p = data + streamLength;
	}
	return true;
}


static int
count_of(const char* text, const char* what)
{
	int count = 0;
	for (const char* p = text; (p = find(p, what)) != NULL; p++)
		count++;
	return count;
}


static void
test_document()
{
	PdfDocument document;
	document.SetPageSize(595.276, 841.89);
	document.SetTitle("\xed\x85\x8c\xec\x8a\xa4\xed\x8a\xb8 (test)");
	document.SetLanguage("ko");

	// 300 glyphs: two Type 3 fonts.
	for (int i = 0; i < 300; i++) {
		int glyph = document.AddGlyph(0xac00 + i, 600 + i);
		check("glyph index", glyph == i);
		document.SetGlyphOutline(glyph, "0 0 m 500 0 l 500 700 l h\n", 0, 0,
			500, 700);
	}
	MdBuffer code;
	document.AppendGlyphCode(code, 299);
	check("glyph font", document.GlyphResource(299) == 1
		&& strcmp(code.String(), "2B") == 0);
	check("glyph advance", document.GlyphAdvance(5) == 605);

	unsigned char rgb[4 * 3 * 3];
	unsigned char alpha[4 * 3];
	for (int i = 0; i < 12; i++) {
		rgb[i * 3] = i * 20;
		rgb[i * 3 + 1] = 255 - i;
		rgb[i * 3 + 2] = 7;
		alpha[i] = i * 21;
	}
	check("image", document.AddImage(4, 3, rgb, alpha) == 0);
	check("image without alpha", document.AddImage(4, 3, rgb, NULL) == 1);

	for (int page = 0; page < 3; page++) {
		check("page index", document.AddPage() == page);
		MdBuffer& content = document.PageContent(page);
		content.Append("BT /F0 12 Tf 72 700 Td <000102> Tj ET\n");
		content.Append("BT /F1 12 Tf 72 680 Td <2B> Tj ET\n");
		content.Append("q 40 0 0 30 72 500 cm /Im0 Do Q\n");
	}
	for (int i = 0; i < 5; i++)
		document.AddLink(1, 72, 600, 200, 612, "https://example.com/(a)", 23);

	MdBuffer pdf;
	document.Write(pdf);
	const char* text = pdf.String();
	sEnd = text + pdf.Length();

	check("header", strncmp(text, "%PDF-1.4\n", 9) == 0);
	check("trailer", strcmp(text + pdf.Length() - 6, "%%EOF\n") == 0);
	check("xref offsets", check_xref(text, pdf.Length()));
	int streams = 0;
	check("streams", check_streams(text, pdf.Length(), streams));
	// 2 ToUnicode maps, 300 glyphs, 2 images + 1 mask, 3 pages.
	check("stream count", streams == 2 + 300 + 3 + 3);
	check("type 3 fonts", count_of(text, "/Subtype /Type3") == 2);
	check("font resources", find(text, "/Font << /F0 ") != NULL
		&& find(text, " /F1 ") != NULL);
	check("second font size", find(text, "/LastChar 43 ") != NULL);
	check("soft mask", count_of(text, "/SMask ") == 1);
	check("links", count_of(text, "/Subtype /Link") == 5);
	check("link escaped", find(text, "(https://example.com/\\(a\\))")
		!= NULL);
	check("page count", find(text, "/Count 3 ") != NULL);
	check("title in UTF-16", find(text, "/Title <FEFFD14CC2A4D2B8") != NULL);
	check("language", find(text, "/Lang (ko)") != NULL);
	check("no outline", find(text, "/Outlines") == NULL);
}


// #pragma mark - a TrueType font to test with


static void
put16(MdBuffer& out, unsigned int value)
{
	out.Append((char)((value >> 8) & 0xff));
	out.Append((char)(value & 0xff));
}


static void
put32(MdBuffer& out, unsigned long value)
{
	put16(out, (value >> 16) & 0xffff);
	put16(out, value & 0xffff);
}


static unsigned int
get16(const unsigned char* p)
{
	return (p[0] << 8) | p[1];
}


static unsigned long
get32(const unsigned char* p)
{
	return ((unsigned long)get16(p) << 16) | get16(p + 2);
}


// A triangle, one contour of three on-curve points.
static void
simple_glyph(MdBuffer& out, int x0, int y0, int x1, int y1, int x2, int y2)
{
	put16(out, 1);
	put16(out, 0); put16(out, 0); put16(out, 500); put16(out, 700);
	put16(out, 2);		// last point of the contour
	put16(out, 0);		// no instructions
	out.Append((char)1); out.Append((char)1); out.Append((char)1);
	put16(out, x0); put16(out, x1 - x0); put16(out, x2 - x1);
	put16(out, y0); put16(out, y1 - y0); put16(out, y2 - y1);
	if (out.Length() % 2 != 0)
		out.Append('\0');
}


// Glyphs: 0 .notdef, 1 "A", 2 "B" (and U+1F600 through format 12), 3 "Ä"
// built from 1 and 4, 4 a dieresis, 5 the space. Four full metrics, so 4
// and 5 take glyph 3's advance. withFormat12 adds a format 12 map.
static void
make_font(MdBuffer& font, unsigned long base, bool withFormat12)
{
	MdBuffer glyf, loca;
	for (int g = 0; g < 6; g++) {
		put16(loca, glyf.Length() / 2);
		switch (g) {
			case 0: simple_glyph(glyf, 0, 0, 400, 0, 200, 600); break;
			case 1: simple_glyph(glyf, 0, 0, 500, 0, 250, 700); break;
			case 2: simple_glyph(glyf, 0, 0, 450, 0, 0, 700); break;
			case 3:
				put16(glyf, 0xffff);
				put16(glyf, 0); put16(glyf, 0); put16(glyf, 500);
				put16(glyf, 800);
				put16(glyf, 0x0023);	// words, x/y values, more
				put16(glyf, 1);
				put16(glyf, 0); put16(glyf, 0);
				put16(glyf, 0x0003);
				put16(glyf, 4);
				put16(glyf, 0); put16(glyf, 100);
				break;
			case 4: simple_glyph(glyf, 100, 650, 400, 650, 250, 750); break;
			case 5: break;
		}
	}
	put16(loca, glyf.Length() / 2);

	MdBuffer head;
	put32(head, 0x00010000UL); put32(head, 0x00010000UL);
	put32(head, 0); put32(head, 0x5f0f3cf5UL);
	put16(head, 0); put16(head, 1000);
	for (int i = 0; i < 4; i++)
		put32(head, 0);
	put16(head, 0); put16(head, (unsigned)-250 & 0xffff);
	put16(head, 600); put16(head, 900);
	put16(head, 1);			// macStyle: bold
	put16(head, 8); put16(head, 2);
	put16(head, 0);			// short loca
	put16(head, 0);

	MdBuffer hhea;
	put32(hhea, 0x00010000UL);
	put16(hhea, 880); put16(hhea, (unsigned)-120 & 0xffff); put16(hhea, 0);
	put16(hhea, 600);
	for (int i = 0; i < 11; i++)
		put16(hhea, 0);
	put16(hhea, 4);			// numberOfHMetrics

	MdBuffer maxp;
	put32(maxp, 0x00010000UL);
	put16(maxp, 6);
	for (int i = 0; i < 13; i++)
		put16(maxp, i == 6 ? 2 : 0);

	MdBuffer hmtx;
	put16(hmtx, 500); put16(hmtx, 0);
	put16(hmtx, 600); put16(hmtx, 0);
	put16(hmtx, 550); put16(hmtx, 0);
	put16(hmtx, 610); put16(hmtx, 0);
	put16(hmtx, 100);		// lsb of 4
	put16(hmtx, 0);			// lsb of 5

	// Format 4: space, A-B by delta, Ä through the glyph array.
	MdBuffer map4;
	put16(map4, 4); put16(map4, 0); put16(map4, 0);
	put16(map4, 8); put16(map4, 8); put16(map4, 2); put16(map4, 0);
	put16(map4, 0x20); put16(map4, 0x42); put16(map4, 0xc4);
	put16(map4, 0xffff);
	put16(map4, 0);
	put16(map4, 0x20); put16(map4, 0x41); put16(map4, 0xc4);
	put16(map4, 0xffff);
	put16(map4, (5 - 0x20) & 0xffff); put16(map4, (1 - 0x41) & 0xffff);
	put16(map4, 0); put16(map4, 1);
	put16(map4, 0); put16(map4, 0); put16(map4, 4); put16(map4, 0);
	put16(map4, 3);
	MdBuffer fixed;
	fixed.Append(map4.String(), 2);
	put16(fixed, map4.Length());
	fixed.Append(map4.String() + 4, map4.Length() - 4);

	MdBuffer map12;
	put16(map12, 12); put16(map12, 0); put32(map12, 16 + 4 * 12);
	put32(map12, 0); put32(map12, 4);
	unsigned long groups[4][3] = { { 0x20, 0x20, 5 }, { 0x41, 0x42, 1 },
		{ 0xc4, 0xc4, 3 }, { 0x1f600, 0x1f600, 2 } };
	for (int i = 0; i < 4; i++) {
		put32(map12, groups[i][0]);
		put32(map12, groups[i][1]);
		put32(map12, groups[i][2]);
	}

	MdBuffer cmap;
	put16(cmap, 0);
	put16(cmap, withFormat12 ? 2 : 1);
	unsigned long offset = withFormat12 ? 20 : 12;
	put16(cmap, 3); put16(cmap, 1); put32(cmap, offset);
	if (withFormat12) {
		put16(cmap, 3); put16(cmap, 10);
		put32(cmap, offset + fixed.Length());
	}
	cmap.Append(fixed.String(), fixed.Length());
	if (withFormat12)
		cmap.Append(map12.String(), map12.Length());

	// Names in UTF-16BE, one Mac Roman to be passed over.
	MdBuffer name;
	const char* names[3] = { "Test Sans", "Bold", "TestSans-Bold" };
	int ids[3] = { 1, 2, 6 };
	put16(name, 0); put16(name, 4); put16(name, 6 + 4 * 12);
	MdBuffer strings;
	put16(name, 1); put16(name, 0); put16(name, 0); put16(name, 1);
	put16(name, 3); put16(name, 0);
	strings.Append("Mac");
	for (int i = 0; i < 3; i++) {
		put16(name, 3); put16(name, 1); put16(name, 0x409);
		put16(name, ids[i]);
		put16(name, strlen(names[i]) * 2);
		put16(name, strings.Length());
		for (const char* c = names[i]; *c != '\0'; c++)
			put16(strings, *c);
	}
	name.Append(strings.String(), strings.Length());

	MdBuffer post;
	put32(post, 0x00020000UL);
	put32(post, 0xfff38000UL);	// -12.5 degrees
	put16(post, 0); put16(post, 0);
	put32(post, 1);				// fixed pitch
	for (int i = 0; i < 4; i++)
		put32(post, 0);

	MdBuffer os2;
	put16(os2, 2); put16(os2, 500); put16(os2, 700);
	while (os2.Length() < 62)
		put16(os2, 0);
	put16(os2, 0x20);			// bold
	while (os2.Length() < 88)
		put16(os2, 0);
	put16(os2, 690);			// cap height
	while (os2.Length() < 96)
		put16(os2, 0);

	MdBuffer prep;
	prep.Append("\xb0\x01", 2);

	struct { const char* tag; MdBuffer* data; } tables[11] = {
		{ "OS/2", &os2 }, { "cmap", &cmap }, { "glyf", &glyf },
		{ "head", &head }, { "hhea", &hhea }, { "hmtx", &hmtx },
		{ "loca", &loca }, { "maxp", &maxp }, { "name", &name },
		{ "post", &post }, { "prep", &prep }
	};
	put32(font, 0x00010000UL);
	put16(font, 11); put16(font, 128); put16(font, 3); put16(font, 48);
	unsigned long at = base + 12 + 11 * 16;
	for (int i = 0; i < 11; i++) {
		font.Append(tables[i].tag, 4);
		put32(font, 0);
		put32(font, at);
		put32(font, tables[i].data->Length());
		at += (tables[i].data->Length() + 3) & ~3UL;
	}
	for (int i = 0; i < 11; i++) {
		font.Append(tables[i].data->String(), tables[i].data->Length());
		while (font.Length() % 4 != 0)
			font.Append('\0');
	}
}


// A table of a font in memory, through its directory.
static bool
font_table(const MdBuffer& font, const char* tag, const unsigned char*& data,
	unsigned long& length)
{
	const unsigned char* p = (const unsigned char*)font.String();
	if (font.Length() < 12)
		return false;
	int count = get16(p + 4);
	for (int i = 0; i < count && 12 + i * 16 + 16 <= (int)font.Length(); i++) {
		const unsigned char* r = p + 12 + i * 16;
		if (memcmp(r, tag, 4) == 0) {
			data = p + get32(r + 8);
			length = get32(r + 12);
			return get32(r + 8) + length <= font.Length();
		}
	}
	return false;
}


static unsigned long
checksum(const unsigned char* data, unsigned long length)
{
	unsigned long sum = 0;
	for (unsigned long i = 0; i < length; i += 4) {
		unsigned char word[4] = { 0, 0, 0, 0 };
		for (unsigned long k = 0; k < 4 && i + k < length; k++)
			word[k] = data[i + k];
		sum = (sum + get32(word)) & 0xffffffffUL;
	}
	return sum;
}


// Every table's checksum, and head's adjustment over the whole file.
static bool
check_checksums(const MdBuffer& font)
{
	const unsigned char* p = (const unsigned char*)font.String();
	if (font.Length() < 12)
		return false;
	int count = get16(p + 4);
	for (int i = 0; i < count; i++) {
		const unsigned char* r = p + 12 + i * 16;
		unsigned long sum = checksum(p + get32(r + 8), get32(r + 12));
		if (memcmp(r, "head", 4) == 0) {
			// Taken with checkSumAdjustment as 0.
			sum = (sum - get32(p + get32(r + 8) + 8)) & 0xffffffffUL;
		}
		if (sum != get32(r + 4))
			return false;
	}
	return checksum(p, font.Length()) == 0xb1b0afbaUL;
}


static void
test_font_file()
{
	MdBuffer data;
	make_font(data, 0, false);
	FontFile font;
	check("font opens", font.OpenMemory(data.String(), data.Length()));
	check("font faces", font.CountFaces() == 1);
	MdBuffer text;
	check("font family", font.GetName(1, text)
		&& strcmp(text.String(), "Test Sans") == 0);
	check("font style", font.GetName(2, text)
		&& strcmp(text.String(), "Bold") == 0);
	check("font no name 16", !font.GetName(16, text));
	check("font kind", font.HasTrueTypeOutlines() && !font.IsVariable());
	check("font bold italic fixed", font.IsBold() && font.IsItalic()
		&& font.IsFixedPitch() && font.ItalicAngle() == -12.5);
	check("font metrics", font.UnitsPerEm() == 1000
		&& font.CountGlyphs() == 6 && font.Ascender() == 880
		&& font.Descender() == -120 && font.CapHeight() == 690
		&& font.Weight() == 700 && font.BoundingBox()[1] == -250);
	check("format 4 delta", font.GlyphFor('A') == 1
		&& font.GlyphFor('B') == 2 && font.GlyphFor(' ') == 5);
	check("format 4 array", font.GlyphFor(0xc4) == 3);
	check("format 4 missing", font.GlyphFor('C') == 0
		&& font.GlyphFor(0x1f600) == 0);
	check("advances", font.Advance(1) == 600 && font.Advance(3) == 610
		&& font.Advance(5) == 610 && font.Advance(99) == 0);

	// Ä and the space: Ä brings A and the dieresis along after them.
	int wanted[3] = { 0, 3, 5 };
	MdBuffer subset;
	check("subset", font.Subset(wanted, 3, subset));
	check("subset checksums", check_checksums(subset));
	FontFile cut;
	check("subset opens", cut.OpenMemory(subset.String(), subset.Length()));
	check("subset glyphs", cut.CountGlyphs() == 5
		&& cut.HasTrueTypeOutlines() && !cut.HasTable("fpgm")
		&& cut.HasTable("prep"));
	check("subset advances", cut.Advance(0) == 500 && cut.Advance(1) == 610
		&& cut.Advance(2) == 610 && cut.Advance(3) == 600
		&& cut.Advance(4) == 610);
	check("subset names kept", cut.GetName(6, text)
		&& strcmp(text.String(), "TestSans-Bold") == 0);
	check("subset italic kept", cut.ItalicAngle() == -12.5);

	const unsigned char* glyf;
	const unsigned char* loca;
	unsigned long glyfLength, locaLength;
	bool tables = font_table(subset, "glyf", glyf, glyfLength)
		&& font_table(subset, "loca", loca, locaLength);
	check("subset long loca", tables && locaLength == 6 * 4);
	if (tables && locaLength == 6 * 4) {
		const unsigned char* composite = glyf + get32(loca + 4);
		check("subset composite", (short)get16(composite) == -1
			&& get16(composite + 12) == 3 && get16(composite + 20) == 4);
		check("subset empty space", get32(loca + 8) == get32(loca + 12));
		check("subset end", get32(loca + 20) == glyfLength);
	}

	// Format 12 is preferred, and reaches beyond the BMP.
	data.Clear();
	make_font(data, 0, true);
	check("font 12 opens", font.OpenMemory(data.String(), data.Length()));
	check("format 12", font.GlyphFor('A') == 1 && font.GlyphFor(0xc4) == 3
		&& font.GlyphFor(0x1f600) == 2 && font.GlyphFor('C') == 0);

	// A collection of two faces, both pointing at the same tables.
	MdBuffer collection;
	collection.Append("ttcf", 4);
	put32(collection, 0x00010000UL);
	put32(collection, 2);
	put32(collection, 20);
	put32(collection, 20);
	MdBuffer inner;
	make_font(inner, 20, true);
	collection.Append(inner.String(), inner.Length());
	check("collection", font.OpenMemory(collection.String(),
		collection.Length()) && font.CountFaces() == 2
		&& font.SelectFace(1) && font.GlyphFor('B') == 2
		&& !font.SelectFace(2));
	check("collection subset", font.Subset(wanted, 3, subset)
		&& check_checksums(subset));

	check("not a font", !font.OpenMemory("hello world, not a font", 23));
	check("missing file", !font.Open("/nonexistent/font.ttf"));
}


// A real font, if one of these is on the host.
static void
test_system_font()
{
	static const char* const kPaths[] = {
		"/boot/system/data/fonts/ttfonts/NotoSans-Regular.ttf",
		"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
		"/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
		"/System/Library/Fonts/Supplemental/Arial.ttf",
		"/Library/Fonts/Arial.ttf",
		NULL
	};
	FontFile font;
	const char* path = NULL;
	for (int i = 0; kPaths[i] != NULL; i++) {
		if (font.Open(kPaths[i]) && font.HasTrueTypeOutlines()) {
			path = kPaths[i];
			break;
		}
	}
	if (path == NULL) {
		printf("pdf: no system TrueType font here, skipped\n");
		return;
	}

	const char* text = "Hello, Wörld! fi";
	int glyphs[32];
	int count = 0;
	glyphs[count++] = 0;
	bool mapped = true;
	for (const char* p = text; *p != '\0'; p++) {
		unsigned int c = (unsigned char)*p;
		if (c == 0xc3) {
			c = 0xc0 | (p[1] & 0x3f);
			p++;
		}
		int glyph = font.GlyphFor(c);
		mapped = mapped && glyph > 0;
		glyphs[count++] = glyph;
	}
	check("system font maps", mapped);
	MdBuffer subset;
	check("system font subset", font.Subset(glyphs, count, subset)
		&& check_checksums(subset));
	FontFile cut;
	check("system subset opens", cut.OpenMemory(subset.String(),
		subset.Length()) && cut.CountGlyphs() >= count);
	bool advances = true;
	for (int i = 0; i < count; i++)
		advances = advances && cut.Advance(i) == font.Advance(glyphs[i]);
	check("system subset advances", advances);
	printf("pdf: %s cut to %d glyphs, %lu bytes\n", path, cut.CountGlyphs(),
		(unsigned long)subset.Length());
}


// #pragma mark - embedded fonts, bookmarks and links


static void
test_embedded_document()
{
	MdBuffer data;
	make_font(data, 0, false);
	FontFile font;
	font.OpenMemory(data.String(), data.Length());

	PdfDocument document;
	pdf_font_info info;
	info.name = "TestSans-Bold";
	info.ascent = 880;
	info.descent = -120;
	info.capHeight = 690;
	info.bounds[0] = 0;
	info.bounds[1] = -250;
	info.bounds[2] = 600;
	info.bounds[3] = 900;
	info.italicAngle = -12.5;
	info.weight = 700;
	info.fixedPitch = false;
	info.italic = true;
	int embedded = document.AddFont(info);
	check("font number", embedded == 0);

	// A Type 3 glyph in between: it gets a font resource of its own.
	int a = document.AddFontGlyph(embedded, 'A', 600);
	int outline = document.AddGlyph(0xd55c, 1000);
	int umlaut = document.AddFontGlyph(embedded, 0xc4, 610);
	check("font glyph count", document.CountFontGlyphs(embedded) == 2);
	MdBuffer code;
	document.AppendGlyphCode(code, a);
	document.AppendGlyphCode(code, umlaut);
	document.AppendGlyphCode(code, outline);
	check("glyph codes", strcmp(code.String(), "0001000200") == 0);
	check("glyph resources", document.GlyphResource(a) == 0
		&& document.GlyphResource(outline) == 1);

	int glyphs[3] = { 0, font.GlyphFor('A'), font.GlyphFor(0xc4) };
	MdBuffer subset;
	font.Subset(glyphs, 3, subset);
	document.SetFontProgram(embedded, subset.String(), subset.Length());

	for (int p = 0; p < 2; p++) {
		document.AddPage();
		document.PageContent(p).Append(
			"BT /F0 12 Tf 72 700 Td <00010002> Tj ET\n");
	}
	// Two at level 1, with a 2 and a 3 under the second; a 2 after a 3
	// goes back up a level.
	document.AddBookmark(1, "One", 0, 800);
	document.AddBookmark(1, "\xed\x95\x9c Two", 0, 500);
	document.AddBookmark(2, "Two.one", 1, 800);
	document.AddBookmark(3, "Two.one.a", 1, 700);
	document.AddBookmark(2, "Two.two", 1, 600);
	document.AddDestination("two", 0, 500);
	document.AddDestination("two", 1, 100);
	document.AddLink(0, 72, 600, 200, 612, "#two", 4);
	document.AddLink(0, 72, 580, 200, 592, "#nowhere", 8);
	document.AddLink(1, 72, 580, 200, 592,
		"https://example.com/\xed\x95\x9c a", 26);

	MdBuffer pdf;
	document.Write(pdf);
	const char* text = pdf.String();
	sEnd = text + pdf.Length();

	check("embedded xref", check_xref(text, pdf.Length()));
	int streams = 0;
	check("embedded streams", check_streams(text, pdf.Length(), streams));
	check("type 0", count_of(text, "/Subtype /Type0") == 1
		&& find(text, "/Encoding /Identity-H") != NULL);
	check("cid font", find(text, "/Subtype /CIDFontType2") != NULL
		&& find(text, "/CIDToGIDMap /Identity") != NULL
		&& find(text, "/W [1 [600 610]]") != NULL);
	check("subset name", find(text, "+TestSans-Bold") != NULL);
	char length1[64];
	snprintf(length1, sizeof(length1), "/Length1 %lu ",
		(unsigned long)subset.Length());
	check("font file", find(text, "/FontFile2 ") != NULL
		&& find(text, length1) != NULL);
	check("descriptor", find(text, "/Flags 68 ") != NULL
		&& find(text, "/ItalicAngle -12.5 ") != NULL
		&& find(text, "/CapHeight 690 ") != NULL);
	check("both kinds", count_of(text, "/Subtype /Type3") == 1
		&& find(text, "/Font << /F0 ") != NULL && find(text, " /F1 ") != NULL);

	check("outline", find(text, "/Outlines ") != NULL
		&& find(text, "/PageMode /UseOutlines") != NULL
		&& find(text, "<< /Type /Outlines /First ") != NULL);
	check("outline items", count_of(text, "<< /Title ") == 5);
	check("outline unicode", find(text, "/Title <FEFFD55C00200054") != NULL);
	// The root counts all five, the second bookmark its three, Two.one one.
	check("outline counts", find(text, " /Count 5 >>") != NULL
		&& find(text, " /Count 3 /Dest") != NULL
		&& find(text, " /Count 1 /Dest") != NULL);

	check("links kept", count_of(text, "/Subtype /Link") == 2);
	check("internal link", find(text, "/Dest [") != NULL
		&& find(text, " /XYZ null 500 null]") != NULL);
	check("uri escaped", find(text, "(https://example.com/%ED%95%9C%20a)")
		!= NULL);
}


static void
check_anchor(const char* heading, const char* expected)
{
	MdBuffer out;
	md_heading_anchor(heading, strlen(heading), out);
	char name[96];
	snprintf(name, sizeof(name), "anchor %s", expected);
	check(name, strcmp(out.String(), expected) == 0);
	if (strcmp(out.String(), expected) != 0)
		fprintf(stderr, "  got %s\n", out.String());
}


static void
test_anchors()
{
	check_anchor("Getting Started", "getting-started");
	check_anchor("What's new in 1.3?", "whats-new-in-13");
	check_anchor("foo_bar -- baz", "foo_bar----baz");
	check_anchor("\xed\x95\x9c\xea\xb5\xad\xec\x96\xb4 \xec\x84\xa4\xec\xb9\x98!",
		"\xed\x95\x9c\xea\xb5\xad\xec\x96\xb4-\xec\x84\xa4\xec\xb9\x98");
	// Japanese punctuation goes, the letters stay.
	check_anchor("\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x80\x81"
		"\xe3\x81\xa6\xe3\x81\x99\xe3\x81\xa8\xe3\x80\x82",
		"\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81\xa6\xe3\x81\x99"
		"\xe3\x81\xa8");
	check_anchor("\xc3\x9c" "ber \xe2\x80\x9cQuotes\xe2\x80\x9d",
		"\xc3\xbc" "ber-quotes");
	check_anchor("", "");
}


int
main()
{
	test_deflate();
	test_numbers();
	test_document();
	test_font_file();
	test_system_font();
	test_embedded_document();
	test_anchors();
	printf("pdf: %d checks, %d failed\n", sChecks, sFailures);
	return sFailures > 0 ? 1 : 0;
}
