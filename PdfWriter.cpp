/*
 * PdfWriter -- see PdfWriter.h.
 *
 * Distributed under the terms of the MIT License.
 */

#include "PdfWriter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>


// #pragma mark - deflate


namespace {

// Bits go out least significant first, as deflate wants them.
class BitWriter {
public:
	BitWriter(MdBuffer& out)
		:
		fOut(out),
		fBits(0),
		fCount(0)
	{
	}

	void Put(unsigned long value, int count)
	{
		fBits |= value << fCount;
		fCount += count;
		while (fCount >= 8) {
			fOut.Append((char)(fBits & 0xff));
			fBits >>= 8;
			fCount -= 8;
		}
	}

	// Huffman codes are defined most significant bit first.
	void PutCode(unsigned long code, int count)
	{
		unsigned long reversed = 0;
		for (int i = 0; i < count; i++) {
			reversed = (reversed << 1) | (code & 1);
			code >>= 1;
		}
		Put(reversed, count);
	}

	void Flush()
	{
		if (fCount > 0)
			fOut.Append((char)(fBits & 0xff));
		fBits = 0;
		fCount = 0;
	}

private:
	MdBuffer&		fOut;
	unsigned long	fBits;
	int				fCount;
};


const unsigned short kLengthBase[29] = {
	3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59,
	67, 83, 99, 115, 131, 163, 195, 227, 258
};
const unsigned char kLengthExtra[29] = {
	0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4,
	5, 5, 5, 5, 0
};
const unsigned short kDistanceBase[30] = {
	1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513,
	769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
};
const unsigned char kDistanceExtra[30] = {
	0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10,
	11, 11, 12, 12, 13, 13
};


void
put_literal(BitWriter& bits, int symbol)
{
	if (symbol < 144)
		bits.PutCode(0x30 + symbol, 8);
	else if (symbol < 256)
		bits.PutCode(0x190 + symbol - 144, 9);
	else if (symbol < 280)
		bits.PutCode(symbol - 256, 7);
	else
		bits.PutCode(0xc0 + symbol - 280, 8);
}


void
put_match(BitWriter& bits, int length, int distance)
{
	int code = 28;
	while (kLengthBase[code] > length)
		code--;
	put_literal(bits, 257 + code);
	if (kLengthExtra[code] > 0)
		bits.Put(length - kLengthBase[code], kLengthExtra[code]);

	code = 29;
	while (kDistanceBase[code] > distance)
		code--;
	bits.PutCode(code, 5);
	if (kDistanceExtra[code] > 0)
		bits.Put(distance - kDistanceBase[code], kDistanceExtra[code]);
}


const int kWindow = 32768;
const int kHashBits = 15;
const int kMaxChain = 48;
const int kMinMatch = 3;
const int kMaxMatch = 258;


inline unsigned int
hash3(const unsigned char* p)
{
	return ((p[0] << 10) ^ (p[1] << 5) ^ p[2]) & ((1 << kHashBits) - 1);
}

}	// namespace


void
pdf_deflate(const void* data, size_t length, MdBuffer& out)
{
	const unsigned char* in = (const unsigned char*)data;

	// zlib header: deflate, 32K window, no dictionary, fastest level.
	out.Append((char)0x78);
	out.Append((char)0x01);

	BitWriter bits(out);
	bits.Put(1, 1);		// last block
	bits.Put(1, 2);		// fixed Huffman codes

	int* head = (int*)malloc(sizeof(int) << kHashBits);
	int* previous = (int*)malloc(sizeof(int) * kWindow);
	if (head == NULL || previous == NULL) {
		// No memory for the match finder: literals only, still valid.
		for (size_t i = 0; i < length; i++)
			put_literal(bits, in[i]);
	} else {
		for (int i = 0; i < (1 << kHashBits); i++)
			head[i] = -1;

		size_t i = 0;
		while (i < length) {
			int bestLength = 0;
			int bestDistance = 0;
			if (i + kMinMatch <= length) {
				unsigned int hash = hash3(in + i);
				int candidate = head[hash];
				int chain = kMaxChain;
				size_t limit = length - i;
				if (limit > (size_t)kMaxMatch)
					limit = kMaxMatch;
				while (candidate >= 0 && chain-- > 0
					&& i - candidate <= (size_t)kWindow - 1) {
					const unsigned char* a = in + candidate;
					const unsigned char* b = in + i;
					if (a[bestLength] == b[bestLength] || bestLength == 0) {
						size_t n = 0;
						while (n < limit && a[n] == b[n])
							n++;
						if ((int)n > bestLength) {
							bestLength = n;
							bestDistance = i - candidate;
							if (n == limit)
								break;
						}
					}
					int next = previous[candidate % kWindow];
					if (next >= candidate)
						break;
					candidate = next;
				}
			}

			int advance = 1;
			if (bestLength >= kMinMatch) {
				put_match(bits, bestLength, bestDistance);
				advance = bestLength;
			} else
				put_literal(bits, in[i]);

			for (int k = 0; k < advance; k++, i++) {
				if (i + kMinMatch <= length) {
					unsigned int hash = hash3(in + i);
					previous[i % kWindow] = head[hash];
					head[hash] = i;
				}
			}
		}
	}
	free(head);
	free(previous);

	put_literal(bits, 256);
	bits.Flush();

	unsigned long a = 1, b = 0;
	for (size_t i = 0; i < length; i++) {
		a = (a + in[i]) % 65521;
		b = (b + a) % 65521;
	}
	unsigned long adler = (b << 16) | a;
	out.Append((char)((adler >> 24) & 0xff));
	out.Append((char)((adler >> 16) & 0xff));
	out.Append((char)((adler >> 8) & 0xff));
	out.Append((char)(adler & 0xff));
}


void
pdf_number(MdBuffer& out, double value, int decimals)
{
	long scale = 1;
	for (int i = 0; i < decimals; i++)
		scale *= 10;

	bool negative = value < 0;
	if (negative)
		value = -value;
	double scaled = value * scale + 0.5;
	if (scaled > 2e15)
		scaled = 2e15;
	long long whole = (long long)scaled;
	long long integer = whole / scale;
	long long fraction = whole % scale;

	if (negative && whole != 0)
		out.Append('-');
	char digits[32];
	snprintf(digits, sizeof(digits), "%lld", integer);
	out.Append(digits);
	if (fraction != 0) {
		char text[16];
		int count = decimals;
		while (fraction % 10 == 0) {
			fraction /= 10;
			count--;
		}
		snprintf(text, sizeof(text), ".%0*lld", count, fraction);
		out.Append(text);
	}
}


// #pragma mark - PdfDocument


struct PdfDocument::glyph {
	unsigned int	unicode;
	double			advance;
	char*			path;
	double			bounds[4];
	int				resource;
	int				code;
};

// A font as the pages see it: /F<n>.
struct PdfDocument::resource {
	bool			type3;
	int*			glyphs;		// by code; code 0 is .notdef for TrueType
	int				count;
	int				capacity;
	// TrueType only.
	pdf_font_info	info;
	char*			name;
	MdBuffer*		program;
	bool			cff;		// program is CFF, not TrueType
};

struct PdfDocument::image {
	int				width;
	int				height;
	unsigned char*	rgb;
	unsigned char*	alpha;
};

struct PdfDocument::link {
	double			rect[4];
	char*			url;
};

struct PdfDocument::page {
	MdBuffer*		content;
	link*			links;
	int				linkCount;
};

struct PdfDocument::place {
	char*			name;		// a destination's name, a bookmark's title
	int				level;
	int				page;
	double			top;
};


template<typename T>
static bool
grow(T*& items, int count, int& capacity)
{
	if (count < capacity)
		return true;
	int newCapacity = capacity > 0 ? capacity * 2 : 16;
	T* newItems = (T*)realloc(items, newCapacity * sizeof(T));
	if (newItems == NULL)
		return false;
	items = newItems;
	capacity = newCapacity;
	return true;
}


PdfDocument::PdfDocument()
	:
	fWidth(595.276),
	fHeight(841.89),
	fGlyphs(NULL),
	fGlyphCount(0),
	fGlyphCapacity(0),
	fResources(NULL),
	fResourceCount(0),
	fResourceCapacity(0),
	fType3Resource(-1),
	fImages(NULL),
	fImageCount(0),
	fImageCapacity(0),
	fPages(NULL),
	fPageCount(0),
	fPageCapacity(0),
	fDestinations(NULL),
	fDestinationCount(0),
	fDestinationCapacity(0),
	fBookmarks(NULL),
	fBookmarkCount(0),
	fBookmarkCapacity(0),
	fOffsets(NULL),
	fObjectCount(0),
	fObjectCapacity(0)
{
}


PdfDocument::~PdfDocument()
{
	for (int i = 0; i < fGlyphCount; i++)
		free(fGlyphs[i].path);
	free(fGlyphs);
	for (int i = 0; i < fResourceCount; i++) {
		free(fResources[i].glyphs);
		free(fResources[i].name);
		delete fResources[i].program;
	}
	free(fResources);
	for (int i = 0; i < fImageCount; i++) {
		free(fImages[i].rgb);
		free(fImages[i].alpha);
	}
	free(fImages);
	for (int i = 0; i < fPageCount; i++) {
		delete fPages[i].content;
		for (int k = 0; k < fPages[i].linkCount; k++)
			free(fPages[i].links[k].url);
		free(fPages[i].links);
	}
	free(fPages);
	for (int i = 0; i < fDestinationCount; i++)
		free(fDestinations[i].name);
	free(fDestinations);
	for (int i = 0; i < fBookmarkCount; i++)
		free(fBookmarks[i].name);
	free(fBookmarks);
	free(fOffsets);
}


void
PdfDocument::SetPageSize(double width, double height)
{
	fWidth = width;
	fHeight = height;
}


void
PdfDocument::SetTitle(const char* utf8)
{
	fTitle.Clear();
	if (utf8 != NULL)
		fTitle.Append(utf8);
}


void
PdfDocument::SetLanguage(const char* language)
{
	fLanguage.Clear();
	if (language != NULL)
		fLanguage.Append(language);
}


int
PdfDocument::_AddResource(bool type3)
{
	if (!grow(fResources, fResourceCount, fResourceCapacity))
		return -1;
	resource& item = fResources[fResourceCount];
	memset(&item, 0, sizeof(item));
	item.type3 = type3;
	return fResourceCount++;
}


// Adds a glyph to a resource under the next free code.
int
PdfDocument::_AddGlyph(int index, unsigned int unicode, double advance)
{
	resource& font = fResources[index];
	if (!grow(fGlyphs, fGlyphCount, fGlyphCapacity)
		|| !grow(font.glyphs, font.count, font.capacity)) {
		return 0;
	}
	glyph& item = fGlyphs[fGlyphCount];
	item.unicode = unicode;
	item.advance = advance;
	item.path = NULL;
	item.bounds[0] = item.bounds[1] = item.bounds[2] = item.bounds[3] = 0;
	item.resource = index;
	item.code = font.count;
	font.glyphs[font.count++] = fGlyphCount;
	return fGlyphCount++;
}


int
PdfDocument::AddGlyph(unsigned int unicode, double advance)
{
	if (fType3Resource < 0 || fResources[fType3Resource].count >= 256)
		fType3Resource = _AddResource(true);
	if (fType3Resource < 0)
		return 0;
	return _AddGlyph(fType3Resource, unicode, advance);
}


void
PdfDocument::SetGlyphOutline(int index, const char* path, double minX,
	double minY, double maxX, double maxY)
{
	if (index < 0 || index >= fGlyphCount)
		return;
	glyph& item = fGlyphs[index];
	free(item.path);
	item.path = path != NULL ? strdup(path) : NULL;
	item.bounds[0] = minX;
	item.bounds[1] = minY;
	item.bounds[2] = maxX;
	item.bounds[3] = maxY;
}


int
PdfDocument::AddFont(const pdf_font_info& info)
{
	int index = _AddResource(false);
	if (index < 0)
		return -1;
	resource& font = fResources[index];
	font.info = info;
	font.name = strdup(info.name != NULL && info.name[0] != '\0'
		? info.name : "Font");
	font.info.name = font.name;
	font.program = new MdBuffer;
	// Code 0 is .notdef, which nothing draws: a placeholder.
	if (!grow(font.glyphs, 0, font.capacity))
		return index;
	font.glyphs[0] = -1;
	font.count = 1;
	return index;
}


int
PdfDocument::AddFontGlyph(int font, unsigned int unicode, double advance)
{
	if (font < 0 || font >= fResourceCount || fResources[font].type3
		|| fResources[font].count >= 0xffff) {
		return AddGlyph(unicode, advance);
	}
	return _AddGlyph(font, unicode, advance);
}


int
PdfDocument::CountFontGlyphs(int font) const
{
	if (font < 0 || font >= fResourceCount || fResources[font].type3)
		return 0;
	return fResources[font].count - 1;
}


void
PdfDocument::SetFontProgram(int font, const void* data, size_t length,
	bool cff)
{
	if (font < 0 || font >= fResourceCount || fResources[font].type3)
		return;
	fResources[font].cff = cff;
	fResources[font].program->Clear();
	fResources[font].program->Append((const char*)data, length);
}


double
PdfDocument::GlyphAdvance(int index) const
{
	if (index < 0 || index >= fGlyphCount)
		return 0;
	return fGlyphs[index].advance;
}


int
PdfDocument::GlyphResource(int index) const
{
	if (index < 0 || index >= fGlyphCount)
		return -1;
	return fGlyphs[index].resource;
}


void
PdfDocument::AppendGlyphCode(MdBuffer& out, int index) const
{
	if (index < 0 || index >= fGlyphCount)
		return;
	const glyph& item = fGlyphs[index];
	char hex[8];
	snprintf(hex, sizeof(hex), fResources[item.resource].type3 ? "%02X"
		: "%04X", item.code);
	out.Append(hex);
}


int
PdfDocument::AddImage(int width, int height, const unsigned char* rgb,
	const unsigned char* alpha)
{
	if (width <= 0 || height <= 0 || rgb == NULL
		|| !grow(fImages, fImageCount, fImageCapacity)) {
		return -1;
	}
	size_t pixels = (size_t)width * height;
	image& item = fImages[fImageCount];
	item.width = width;
	item.height = height;
	item.rgb = (unsigned char*)malloc(pixels * 3);
	item.alpha = alpha != NULL ? (unsigned char*)malloc(pixels) : NULL;
	if (item.rgb == NULL || (alpha != NULL && item.alpha == NULL)) {
		free(item.rgb);
		free(item.alpha);
		return -1;
	}
	memcpy(item.rgb, rgb, pixels * 3);
	if (alpha != NULL)
		memcpy(item.alpha, alpha, pixels);
	return fImageCount++;
}


int
PdfDocument::AddPage()
{
	if (!grow(fPages, fPageCount, fPageCapacity))
		return fPageCount - 1;
	page& item = fPages[fPageCount];
	item.content = new MdBuffer;
	item.links = NULL;
	item.linkCount = 0;
	return fPageCount++;
}


MdBuffer&
PdfDocument::PageContent(int index)
{
	return *fPages[index].content;
}


void
PdfDocument::AddLink(int index, double left, double bottom, double right,
	double top, const char* url, size_t urlLength)
{
	if (index < 0 || index >= fPageCount || url == NULL || urlLength == 0)
		return;
	page& item = fPages[index];
	int capacity = item.linkCount;
	// The capacity is the next power of two at or above the count.
	if ((capacity & (capacity - 1)) == 0) {
		link* links = (link*)realloc(item.links,
			(capacity > 0 ? capacity * 2 : 1) * sizeof(link));
		if (links == NULL)
			return;
		item.links = links;
	}
	link& entry = item.links[item.linkCount];
	entry.rect[0] = left;
	entry.rect[1] = bottom;
	entry.rect[2] = right;
	entry.rect[3] = top;
	entry.url = (char*)malloc(urlLength + 1);
	if (entry.url == NULL)
		return;
	memcpy(entry.url, url, urlLength);
	entry.url[urlLength] = '\0';
	item.linkCount++;
}


void
PdfDocument::AddDestination(const char* name, int pageIndex, double top)
{
	if (name == NULL || pageIndex < 0 || pageIndex >= fPageCount
		|| _FindDestination(name) != NULL
		|| !grow(fDestinations, fDestinationCount, fDestinationCapacity)) {
		return;
	}
	place& item = fDestinations[fDestinationCount];
	item.name = strdup(name);
	item.level = 0;
	item.page = pageIndex;
	item.top = top;
	if (item.name != NULL)
		fDestinationCount++;
}


const PdfDocument::place*
PdfDocument::_FindDestination(const char* name) const
{
	for (int i = 0; i < fDestinationCount; i++) {
		if (strcmp(fDestinations[i].name, name) == 0)
			return &fDestinations[i];
	}
	return NULL;
}


void
PdfDocument::AddBookmark(int level, const char* title, int pageIndex,
	double top)
{
	if (title == NULL || pageIndex < 0 || pageIndex >= fPageCount
		|| !grow(fBookmarks, fBookmarkCount, fBookmarkCapacity)) {
		return;
	}
	place& item = fBookmarks[fBookmarkCount];
	item.name = strdup(title);
	item.level = level < 1 ? 1 : level;
	item.page = pageIndex;
	item.top = top;
	if (item.name != NULL)
		fBookmarkCount++;
}


int
PdfDocument::_Reserve()
{
	if (!grow(fOffsets, fObjectCount + 1, fObjectCapacity))
		return fObjectCount;
	fObjectCount++;
	fOffsets[fObjectCount] = 0;
	return fObjectCount;
}


void
PdfDocument::_Begin(MdBuffer& out, int object)
{
	fOffsets[object] = out.Length();
	out.AppendInt(object);
	out.Append(" 0 obj\n");
}


void
PdfDocument::_Stream(MdBuffer& out, int object, const char* dictionary,
	const void* data, size_t length, bool compress)
{
	MdBuffer packed;
	if (compress && length > 0) {
		pdf_deflate(data, length, packed);
		data = packed.String();
		length = packed.Length();
	}

	_Begin(out, object);
	out.Append("<< ");
	out.Append(dictionary);
	if (compress && length > 0)
		out.Append(" /Filter /FlateDecode");
	out.Append(" /Length ");
	out.AppendInt((long)length);
	out.Append(" >>\nstream\n");
	out.Append((const char*)data, length);
	out.Append("\nendstream\nendobj\n");
}


static void
append_reference(MdBuffer& out, int object)
{
	out.AppendInt(object);
	out.Append(" 0 R");
}


static void
append_hex4(MdBuffer& out, unsigned int value)
{
	char text[8];
	snprintf(text, sizeof(text), "%04X", value & 0xffff);
	out.Append(text);
}


// UTF-16BE hex digits for a code point, a surrogate pair beyond the BMP.
static void
append_utf16(MdBuffer& out, unsigned int unicode)
{
	if (unicode > 0xffff && unicode <= 0x10ffff) {
		unicode -= 0x10000;
		append_hex4(out, 0xd800 + (unicode >> 10));
		append_hex4(out, 0xdc00 + (unicode & 0x3ff));
	} else
		append_hex4(out, unicode);
}


// A text string for the Info dictionary and bookmarks: UTF-16BE with a
// byte order mark.
static void
append_text_string(MdBuffer& out, const char* utf8)
{
	out.Append("<FEFF");
	const unsigned char* p = (const unsigned char*)utf8;
	while (*p != '\0') {
		unsigned int c = *p;
		int extra = 0;
		if (c >= 0xf0) {
			c &= 0x07;
			extra = 3;
		} else if (c >= 0xe0) {
			c &= 0x0f;
			extra = 2;
		} else if (c >= 0xc0) {
			c &= 0x1f;
			extra = 1;
		} else if (c >= 0x80)
			c = 0xfffd;
		p++;
		for (int i = 0; i < extra; i++) {
			if ((*p & 0xc0) != 0x80) {
				c = 0xfffd;
				break;
			}
			c = (c << 6) | (*p & 0x3f);
			p++;
		}
		append_utf16(out, c);
	}
	out.Append(">");
}


// A literal string with the characters PDF treats specially escaped.
static void
append_literal(MdBuffer& out, const char* text)
{
	out.Append('(');
	for (const char* p = text; *p != '\0'; p++) {
		unsigned char c = *p;
		if (c == '(' || c == ')' || c == '\\') {
			out.Append('\\');
			out.Append((char)c);
		} else if (c < 0x20 || c >= 0x7f) {
			char escape[8];
			snprintf(escape, sizeof(escape), "\\%03o", c);
			out.Append(escape);
		} else
			out.Append((char)c);
	}
	out.Append(')');
}


// A URI action's address must be 7-bit ASCII: anything else, and spaces,
// are %-escaped as a browser would.
static void
append_uri(MdBuffer& out, const char* url)
{
	MdBuffer escaped;
	for (const unsigned char* p = (const unsigned char*)url; *p != '\0';
			p++) {
		if (*p <= 0x20 || *p >= 0x7f) {
			char escape[4];
			snprintf(escape, sizeof(escape), "%%%02X", *p);
			escaped.Append(escape);
		} else
			escaped.Append((char)*p);
	}
	append_literal(out, escaped.String());
}


// A PDF name from a PostScript font name: only the characters a name may
// hold as they are.
static void
append_name(MdBuffer& out, const char* text)
{
	for (const unsigned char* p = (const unsigned char*)text; *p != '\0';
			p++) {
		if (*p > 0x20 && *p < 0x7f && strchr("()<>[]{}/%#", *p) == NULL)
			out.Append((char)*p);
	}
}


static void
append_destination(MdBuffer& out, int pageObject, double top)
{
	out.Append("[");
	append_reference(out, pageObject);
	out.Append(" /XYZ null ");
	pdf_number(out, top);
	out.Append(" null]");
}


static void
begin_cmap(MdBuffer& cmap, bool twoBytes)
{
	cmap.Append("/CIDInit /ProcSet findresource begin\n"
		"12 dict begin\nbegincmap\n"
		"/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) "
		"/Supplement 0 >> def\n"
		"/CMapName /Adobe-Identity-UCS def\n/CMapType 2 def\n"
		"1 begincodespacerange\n");
	cmap.Append(twoBytes ? "<0000> <FFFF>\n" : "<00> <FF>\n");
	cmap.Append("endcodespacerange\n");
}


static void
end_cmap(MdBuffer& cmap)
{
	cmap.Append("endcmap\nCMapName currentdict /CMap defineresource pop\n"
		"end\nend\n");
}


void
PdfDocument::_WriteType3(MdBuffer& out, int index, int fontObject,
	int firstObject)
{
	const resource& font = fResources[index];
	int count = font.count;
	int unicodeObject = firstObject;
	int procObject = firstObject + 1;

	double box[4] = { 0, 0, 0, 0 };
	for (int i = 0; i < count; i++) {
		const double* bounds = fGlyphs[font.glyphs[i]].bounds;
		if (bounds[0] == bounds[2] && bounds[1] == bounds[3])
			continue;
		if (bounds[0] < box[0]) box[0] = bounds[0];
		if (bounds[1] < box[1]) box[1] = bounds[1];
		if (bounds[2] > box[2]) box[2] = bounds[2];
		if (bounds[3] > box[3]) box[3] = bounds[3];
	}

	_Begin(out, fontObject);
	out.Append("<< /Type /Font /Subtype /Type3 /Name /F");
	out.AppendInt(index);
	out.Append(" /FontBBox [");
	for (int i = 0; i < 4; i++) {
		out.Append(i > 0 ? " " : "");
		pdf_number(out, box[i], 0);
	}
	out.Append("] /FontMatrix [0.001 0 0 0.001 0 0] /Resources << >>\n"
		"/CharProcs <<");
	for (int i = 0; i < count; i++) {
		out.Append(" /g");
		out.AppendInt(i);
		out.Append(" ");
		append_reference(out, procObject + i);
	}
	out.Append(" >>\n/Encoding << /Type /Encoding /Differences [0");
	for (int i = 0; i < count; i++) {
		out.Append(" /g");
		out.AppendInt(i);
	}
	out.Append("] >>\n/FirstChar 0 /LastChar ");
	out.AppendInt(count - 1);
	out.Append(" /Widths [");
	for (int i = 0; i < count; i++) {
		out.Append(i > 0 ? " " : "");
		pdf_number(out, fGlyphs[font.glyphs[i]].advance, 1);
	}
	out.Append("] /ToUnicode ");
	append_reference(out, unicodeObject);
	out.Append(" >>\nendobj\n");

	MdBuffer cmap;
	begin_cmap(cmap, false);
	for (int start = 0; start < count; start += 100) {
		int n = count - start < 100 ? count - start : 100;
		cmap.AppendInt(n);
		cmap.Append(" beginbfchar\n");
		for (int i = start; i < start + n; i++) {
			char code[16];
			snprintf(code, sizeof(code), "<%02X> <", i);
			cmap.Append(code);
			append_utf16(cmap, fGlyphs[font.glyphs[i]].unicode);
			cmap.Append(">\n");
		}
		cmap.Append("endbfchar\n");
	}
	end_cmap(cmap);
	_Stream(out, unicodeObject, "", cmap.String(), cmap.Length(), true);

	for (int i = 0; i < count; i++) {
		const glyph& item = fGlyphs[font.glyphs[i]];
		MdBuffer proc;
		pdf_number(proc, item.advance, 1);
		proc.Append(" 0 d0\n");
		if (item.path != NULL && item.path[0] != '\0') {
			proc.Append(item.path);
			proc.Append("f\n");
		}
		_Stream(out, procObject + i, "", proc.String(), proc.Length(),
			proc.Length() > 200);
	}
}


// A Type 0 font (fontObject) over a CIDFontType2 (TrueType) or CIDFontType0
// (CFF), with its descriptor, the font program and the ToUnicode map in the
// four objects after it.
void
PdfDocument::_WriteTrueType(MdBuffer& out, int index, int fontObject)
{
	const resource& font = fResources[index];
	int cidObject = fontObject + 1;
	int descriptorObject = fontObject + 2;
	int programObject = fontObject + 3;
	int unicodeObject = fontObject + 4;
	bool embedded = font.program->Length() > 0;
	bool cff = embedded && font.cff;

	// A subset is named with six capital letters in front, different for a
	// different set of glyphs.
	MdBuffer name;
	if (embedded) {
		unsigned long hash = 5381;
		for (int i = 1; i < font.count; i++)
			hash = (hash * 33 + fGlyphs[font.glyphs[i]].unicode) & 0xffffffUL;
		hash = (hash * 33 + index) & 0xffffffffUL;
		for (int i = 0; i < 6; i++) {
			name.Append((char)('A' + hash % 26));
			hash /= 26;
		}
		name.Append('+');
	}
	append_name(name, font.name);

	_Begin(out, fontObject);
	out.Append("<< /Type /Font /Subtype /Type0 /BaseFont /");
	out.Append(name.String());
	out.Append(" /Encoding /Identity-H /DescendantFonts [");
	append_reference(out, cidObject);
	out.Append("] /ToUnicode ");
	append_reference(out, unicodeObject);
	out.Append(" >>\nendobj\n");

	_Begin(out, cidObject);
	out.Append(cff ? "<< /Type /Font /Subtype /CIDFontType0 /BaseFont /"
		: "<< /Type /Font /Subtype /CIDFontType2 /BaseFont /");
	out.Append(name.String());
	out.Append(" /CIDSystemInfo << /Registry (Adobe) /Ordering (Identity)"
		" /Supplement 0 >> /FontDescriptor ");
	append_reference(out, descriptorObject);
	out.Append(" /DW 0");
	if (font.count > 1) {
		out.Append(" /W [1 [");
		for (int i = 1; i < font.count; i++) {
			out.Append(i > 1 ? " " : "");
			pdf_number(out, fGlyphs[font.glyphs[i]].advance, 1);
		}
		out.Append("]]");
	}
	// A CFF font's CIDs are its own (its charset is the identity).
	out.Append(cff ? " >>\nendobj\n" : " /CIDToGIDMap /Identity >>\nendobj\n");

	const pdf_font_info& info = font.info;
	// Symbolic (4): a CID font's glyphs are not in the standard Latin set.
	int flags = 4;
	if (info.fixedPitch)
		flags |= 1;
	if (info.italic)
		flags |= 64;
	_Begin(out, descriptorObject);
	out.Append("<< /Type /FontDescriptor /FontName /");
	out.Append(name.String());
	out.Append(" /Flags ");
	out.AppendInt(flags);
	out.Append(" /FontBBox [");
	for (int i = 0; i < 4; i++) {
		out.Append(i > 0 ? " " : "");
		pdf_number(out, info.bounds[i], 0);
	}
	out.Append("] /ItalicAngle ");
	pdf_number(out, info.italicAngle, 1);
	out.Append(" /Ascent ");
	pdf_number(out, info.ascent, 0);
	out.Append(" /Descent ");
	pdf_number(out, info.descent, 0);
	out.Append(" /CapHeight ");
	pdf_number(out, info.capHeight, 0);
	// No font file says how thick its stems are; this guess from the
	// weight is the usual one.
	int weight = info.weight > 0 ? info.weight : 400;
	out.Append(" /StemV ");
	out.AppendInt(10 + 220 * (weight - 50) / 900 > 10
		? 10 + 220 * (weight - 50) / 900 : 10);
	if (embedded) {
		out.Append(cff ? " /FontFile3 " : " /FontFile2 ");
		append_reference(out, programObject);
	}
	out.Append(" >>\nendobj\n");

	if (embedded) {
		MdBuffer dictionary;
		if (cff)
			dictionary.Append("/Subtype /CIDFontType0C");
		else {
			dictionary.Append("/Length1 ");
			dictionary.AppendInt((long)font.program->Length());
		}
		_Stream(out, programObject, dictionary.String(),
			font.program->String(), font.program->Length(), true);
	} else {
		// The object is reserved either way; an empty one keeps the
		// cross-reference table whole.
		_Begin(out, programObject);
		out.Append("null\nendobj\n");
	}

	MdBuffer cmap;
	begin_cmap(cmap, true);
	for (int start = 1; start < font.count; start += 100) {
		int n = font.count - start < 100 ? font.count - start : 100;
		cmap.AppendInt(n);
		cmap.Append(" beginbfchar\n");
		for (int i = start; i < start + n; i++) {
			char code[16];
			snprintf(code, sizeof(code), "<%04X> <", i);
			cmap.Append(code);
			append_utf16(cmap, fGlyphs[font.glyphs[i]].unicode);
			cmap.Append(">\n");
		}
		cmap.Append("endbfchar\n");
	}
	end_cmap(cmap);
	_Stream(out, unicodeObject, "", cmap.String(), cmap.Length(), true);
}


// The bookmarks: root, then one object per bookmark from first on. Each
// bookmark's parent is the nearest one before it with a lower level.
void
PdfDocument::_WriteOutline(MdBuffer& out, int root, int first,
	const int* pageObjects)
{
	int count = fBookmarkCount;
	int* parent = new int[count];
	int* firstChild = new int[count];
	int* lastChild = new int[count];
	int* previous = new int[count];
	int* next = new int[count];
	int* descendants = new int[count];
	for (int i = 0; i < count; i++) {
		parent[i] = firstChild[i] = lastChild[i] = previous[i] = next[i] = -1;
		descendants[i] = 0;
	}

	int rootFirst = -1;
	int rootLast = -1;
	for (int i = 0; i < count; i++) {
		int p = i - 1;
		while (p >= 0 && fBookmarks[p].level >= fBookmarks[i].level)
			p = parent[p];
		parent[i] = p;
		int& head = p >= 0 ? firstChild[p] : rootFirst;
		int& tail = p >= 0 ? lastChild[p] : rootLast;
		if (head < 0)
			head = i;
		else {
			next[tail] = i;
			previous[i] = tail;
		}
		tail = i;
		for (int a = p; a >= 0; a = parent[a])
			descendants[a]++;
	}

	_Begin(out, root);
	out.Append("<< /Type /Outlines");
	if (count > 0) {
		out.Append(" /First ");
		append_reference(out, first + rootFirst);
		out.Append(" /Last ");
		append_reference(out, first + rootLast);
		out.Append(" /Count ");
		out.AppendInt(count);
	}
	out.Append(" >>\nendobj\n");

	for (int i = 0; i < count; i++) {
		const place& item = fBookmarks[i];
		_Begin(out, first + i);
		out.Append("<< /Title ");
		append_text_string(out, item.name);
		out.Append(" /Parent ");
		append_reference(out, parent[i] >= 0 ? first + parent[i] : root);
		if (previous[i] >= 0) {
			out.Append(" /Prev ");
			append_reference(out, first + previous[i]);
		}
		if (next[i] >= 0) {
			out.Append(" /Next ");
			append_reference(out, first + next[i]);
		}
		if (firstChild[i] >= 0) {
			out.Append(" /First ");
			append_reference(out, first + firstChild[i]);
			out.Append(" /Last ");
			append_reference(out, first + lastChild[i]);
			// Open, showing everything below it.
			out.Append(" /Count ");
			out.AppendInt(descendants[i]);
		}
		out.Append(" /Dest ");
		append_destination(out, pageObjects[item.page], item.top);
		out.Append(" >>\nendobj\n");
	}

	delete[] parent;
	delete[] firstChild;
	delete[] lastChild;
	delete[] previous;
	delete[] next;
	delete[] descendants;
}


void
PdfDocument::Write(MdBuffer& out)
{
	free(fOffsets);
	fOffsets = NULL;
	fObjectCount = 0;
	fObjectCapacity = 0;

	int catalog = _Reserve();
	int pages = _Reserve();
	int info = _Reserve();
	int resources = _Reserve();
	int outline = fBookmarkCount > 0 ? _Reserve() : 0;
	int bookmarks = fObjectCount + 1;
	for (int i = 0; i < fBookmarkCount; i++)
		_Reserve();

	// A Type 3 font takes its ToUnicode map and a procedure per glyph; a
	// TrueType one four more objects (see _WriteTrueType).
	int* fontObjects = new int[fResourceCount > 0 ? fResourceCount : 1];
	int* firstObjects = new int[fResourceCount > 0 ? fResourceCount : 1];
	for (int f = 0; f < fResourceCount; f++) {
		fontObjects[f] = _Reserve();
		firstObjects[f] = fObjectCount + 1;
		int more = fResources[f].type3 ? 1 + fResources[f].count : 4;
		for (int i = 0; i < more; i++)
			_Reserve();
	}

	int* imageObjects = new int[fImageCount > 0 ? fImageCount : 1];
	int* maskObjects = new int[fImageCount > 0 ? fImageCount : 1];
	for (int i = 0; i < fImageCount; i++) {
		imageObjects[i] = _Reserve();
		maskObjects[i] = fImages[i].alpha != NULL ? _Reserve() : 0;
	}

	// Links to a name that no destination has are left out.
	int* pageObjects = new int[fPageCount > 0 ? fPageCount : 1];
	int* contentObjects = new int[fPageCount > 0 ? fPageCount : 1];
	int* linkObjects = new int[fPageCount > 0 ? fPageCount : 1];
	for (int p = 0; p < fPageCount; p++) {
		page& item = fPages[p];
		int kept = 0;
		for (int k = 0; k < item.linkCount; k++) {
			if (item.links[k].url[0] == '#'
				&& _FindDestination(item.links[k].url + 1) == NULL) {
				free(item.links[k].url);
				continue;
			}
			item.links[kept++] = item.links[k];
		}
		item.linkCount = kept;

		pageObjects[p] = _Reserve();
		contentObjects[p] = _Reserve();
		linkObjects[p] = fObjectCount + 1;
		for (int k = 0; k < item.linkCount; k++)
			_Reserve();
	}

	// "%PDF-1.4" and a comment with bytes above 127, so that transfer
	// programs treat the file as binary.
	out.Append("%PDF-1.4\n%\xe2\xe3\xcf\xd3\n");

	_Begin(out, catalog);
	out.Append("<< /Type /Catalog /Pages ");
	append_reference(out, pages);
	if (outline != 0) {
		out.Append(" /Outlines ");
		append_reference(out, outline);
		out.Append(" /PageMode /UseOutlines");
	}
	if (fLanguage.Length() > 0) {
		out.Append(" /Lang ");
		append_literal(out, fLanguage.String());
	}
	out.Append(" /ViewerPreferences << /DisplayDocTitle true >> >>\nendobj\n");

	_Begin(out, pages);
	out.Append("<< /Type /Pages /Kids [");
	for (int p = 0; p < fPageCount; p++) {
		out.Append(p > 0 ? " " : "");
		append_reference(out, pageObjects[p]);
	}
	out.Append("] /Count ");
	out.AppendInt(fPageCount);
	out.Append(" /MediaBox [0 0 ");
	pdf_number(out, fWidth);
	out.Append(" ");
	pdf_number(out, fHeight);
	out.Append("] >>\nendobj\n");

	_Begin(out, info);
	out.Append("<< /Producer (R Markdown) /Creator (R Markdown)");
	if (fTitle.Length() > 0) {
		out.Append(" /Title ");
		append_text_string(out, fTitle.String());
	}
	time_t now = time(NULL);
	struct tm* utc = gmtime(&now);
	if (utc != NULL) {
		char date[40];
		snprintf(date, sizeof(date), "D:%04d%02d%02d%02d%02d%02dZ",
			utc->tm_year + 1900, utc->tm_mon + 1, utc->tm_mday,
			utc->tm_hour, utc->tm_min, utc->tm_sec);
		out.Append(" /CreationDate ");
		append_literal(out, date);
	}
	out.Append(" >>\nendobj\n");

	_Begin(out, resources);
	out.Append("<< /ProcSet [/PDF /Text /ImageB /ImageC]");
	if (fResourceCount > 0) {
		out.Append(" /Font <<");
		for (int f = 0; f < fResourceCount; f++) {
			out.Append(" /F");
			out.AppendInt(f);
			out.Append(" ");
			append_reference(out, fontObjects[f]);
		}
		out.Append(" >>");
	}
	if (fImageCount > 0) {
		out.Append(" /XObject <<");
		for (int i = 0; i < fImageCount; i++) {
			out.Append(" /Im");
			out.AppendInt(i);
			out.Append(" ");
			append_reference(out, imageObjects[i]);
		}
		out.Append(" >>");
	}
	out.Append(" >>\nendobj\n");

	if (outline != 0)
		_WriteOutline(out, outline, bookmarks, pageObjects);

	for (int f = 0; f < fResourceCount; f++) {
		if (fResources[f].type3)
			_WriteType3(out, f, fontObjects[f], firstObjects[f]);
		else
			_WriteTrueType(out, f, fontObjects[f]);
	}

	for (int i = 0; i < fImageCount; i++) {
		const image& item = fImages[i];
		size_t pixels = (size_t)item.width * item.height;
		MdBuffer dictionary;
		dictionary.Append("/Type /XObject /Subtype /Image /Width ");
		dictionary.AppendInt(item.width);
		dictionary.Append(" /Height ");
		dictionary.AppendInt(item.height);
		dictionary.Append(" /ColorSpace /DeviceRGB /BitsPerComponent 8");
		if (item.alpha != NULL) {
			dictionary.Append(" /SMask ");
			append_reference(dictionary, maskObjects[i]);
		}
		_Stream(out, imageObjects[i], dictionary.String(), item.rgb,
			pixels * 3, true);

		if (item.alpha != NULL) {
			dictionary.Clear();
			dictionary.Append("/Type /XObject /Subtype /Image /Width ");
			dictionary.AppendInt(item.width);
			dictionary.Append(" /Height ");
			dictionary.AppendInt(item.height);
			dictionary.Append(" /ColorSpace /DeviceGray /BitsPerComponent 8");
			_Stream(out, maskObjects[i], dictionary.String(), item.alpha,
				pixels, true);
		}
	}

	for (int p = 0; p < fPageCount; p++) {
		const page& item = fPages[p];
		_Begin(out, pageObjects[p]);
		out.Append("<< /Type /Page /Parent ");
		append_reference(out, pages);
		out.Append(" /Resources ");
		append_reference(out, resources);
		out.Append(" /Contents ");
		append_reference(out, contentObjects[p]);
		if (item.linkCount > 0) {
			out.Append(" /Annots [");
			for (int k = 0; k < item.linkCount; k++) {
				out.Append(k > 0 ? " " : "");
				append_reference(out, linkObjects[p] + k);
			}
			out.Append("]");
		}
		out.Append(" >>\nendobj\n");

		_Stream(out, contentObjects[p], "", item.content->String(),
			item.content->Length(), true);

		for (int k = 0; k < item.linkCount; k++) {
			const link& entry = item.links[k];
			_Begin(out, linkObjects[p] + k);
			out.Append("<< /Type /Annot /Subtype /Link /Rect [");
			for (int i = 0; i < 4; i++) {
				out.Append(i > 0 ? " " : "");
				pdf_number(out, entry.rect[i]);
			}
			out.Append("] /Border [0 0 0] ");
			if (entry.url[0] == '#') {
				const place* target = _FindDestination(entry.url + 1);
				out.Append("/Dest ");
				append_destination(out, pageObjects[target->page],
					target->top);
			} else {
				out.Append("/A << /S /URI /URI ");
				append_uri(out, entry.url);
				out.Append(" >>");
			}
			out.Append(" >>\nendobj\n");
		}
	}

	long xref = out.Length();
	out.Append("xref\n0 ");
	out.AppendInt(fObjectCount + 1);
	out.Append("\n0000000000 65535 f \n");
	for (int i = 1; i <= fObjectCount; i++) {
		char entry[24];
		snprintf(entry, sizeof(entry), "%010ld 00000 n \n", fOffsets[i]);
		out.Append(entry);
	}
	out.Append("trailer\n<< /Size ");
	out.AppendInt(fObjectCount + 1);
	out.Append(" /Root ");
	append_reference(out, catalog);
	out.Append(" /Info ");
	append_reference(out, info);
	out.Append(" >>\nstartxref\n");
	out.AppendInt(xref);
	out.Append("\n%%EOF\n");

	delete[] fontObjects;
	delete[] firstObjects;
	delete[] imageObjects;
	delete[] maskObjects;
	delete[] pageObjects;
	delete[] contentObjects;
	delete[] linkObjects;
}
