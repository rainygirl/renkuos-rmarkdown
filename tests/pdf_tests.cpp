/*
 * Host tests for PdfWriter: the deflate encoder is checked by inflating its
 * output again (a small fixed-Huffman inflater is included here, so no zlib
 * is needed), and a document is written and its cross-reference table,
 * stream lengths and fonts checked.
 *
 *   tests/run.sh
 *
 * Plain C++98 like the code it tests.
 */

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
	check("glyph font", PdfDocument::GlyphFont(299) == 1
		&& PdfDocument::GlyphCode(299) == 43);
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
		content.Append("BT /T0 12 Tf 72 700 Td <000102> Tj ET\n");
		content.Append("BT /T1 12 Tf 72 680 Td <2B> Tj ET\n");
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
	check("font resources", find(text, "/Font << /T0 ") != NULL
		&& find(text, " /T1 ") != NULL);
	check("second font size", find(text, "/LastChar 43 ") != NULL);
	check("soft mask", count_of(text, "/SMask ") == 1);
	check("links", count_of(text, "/Subtype /Link") == 5);
	check("link escaped", find(text, "(https://example.com/\\(a\\))")
		!= NULL);
	check("page count", find(text, "/Count 3 ") != NULL);
	check("title in UTF-16", find(text, "/Title <FEFFD14CC2A4D2B8") != NULL);
	check("language", find(text, "/Lang (ko)") != NULL);
}


int
main()
{
	test_deflate();
	test_numbers();
	test_document();
	printf("pdf: %d checks, %d failed\n", sChecks, sFailures);
	return sFailures > 0 ? 1 : 0;
}
