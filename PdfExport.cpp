/*
 * PdfExport -- see PdfExport.h.
 *
 * The layout is done here rather than through a print job: Haiku has no
 * PDF printer driver to print into, so the document is set in lines and
 * pages by hand, measured with the same glyph advances that end up in the
 * file. Text uses the user's plain and fixed fonts; characters they lack
 * (Hangul, kana, Han in a Latin font) come from a font on the system that
 * has them, usually Noto Sans CJK.
 *
 * Each font's file is looked up in the system's font folders by family and
 * style, a variable font's named instances included (app_server lists each
 * as a style). TrueType and CFF fonts are embedded as themselves, cut down
 * to the glyphs used; a variable CFF2 font (Noto Sans CJK) is cut at the
 * instance app_server draws. Anything else (variable TrueType fonts,
 * styles app_server makes up by slanting or thickening another) is drawn
 * as outlines in a Type 3 font, and so is a font whose file turns out not
 * to be one FontFile can cut down. See PdfWriter.h.
 *
 * Distributed under the terms of the MIT License.
 */

#include "PdfExport.h"

#include <Bitmap.h>
#include <File.h>
#include <FindDirectory.h>
#include <Font.h>
#include <List.h>
#include <NodeInfo.h>
#include <Path.h>
#include <Shape.h>
#include <String.h>
#include <StringList.h>
#include <TranslationUtils.h>

#include <dirent.h>
#include <math.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FontFile.h"
#include "MarkdownHtml.h"
#include "PdfWriter.h"


// A4 in points, with 20 mm at the sides and a little more at the top and
// bottom, where the page number goes.
static const float kPageWidth = 595.276f;
static const float kPageHeight = 841.89f;
static const float kMarginSide = 56.69f;
static const float kMarginTop = 62.36f;
static const float kMarginBottom = 62.36f;
static const float kBaseSize = 10.5f;

// Glyph outlines are taken at this size, so their units are 1/1000 em.
static const float kOutlineSize = 1000.0f;
static const int32 kShapesPerCall = 8;

enum {
	kStyleBold = 1,
	kStyleItalic = 2,
	kStyleMono = 4,
	kStyleCount = 8
};


struct pdf_color {
	float	red;
	float	green;
	float	blue;
};

static const pdf_color kInk = { 0.13f, 0.13f, 0.12f };
static const pdf_color kQuoteInk = { 0.36f, 0.36f, 0.34f };
static const pdf_color kLinkInk = { 0.12f, 0.36f, 0.66f };
static const pdf_color kMarkerInk = { 0.40f, 0.40f, 0.38f };
static const pdf_color kRuleInk = { 0.80f, 0.79f, 0.76f };
static const pdf_color kBarInk = { 0.84f, 0.83f, 0.80f };
static const pdf_color kCodePaper = { 0.955f, 0.952f, 0.945f };
static const pdf_color kHeaderPaper = { 0.94f, 0.937f, 0.93f };
static const pdf_color kFooterInk = { 0.55f, 0.55f, 0.53f };


template<typename T>
static bool
grow_array(T*& items, int32 count, int32& capacity)
{
	if (count < capacity)
		return true;
	int32 newCapacity = capacity > 0 ? capacity * 2 : 64;
	T* newItems = (T*)realloc(items, newCapacity * sizeof(T));
	if (newItems == NULL)
		return false;
	items = newItems;
	capacity = newCapacity;
	return true;
}


static uint32
decode_utf8(const char* text, size_t length, size_t& i)
{
	const unsigned char* p = (const unsigned char*)text;
	uint32 c = p[i++];
	int extra = 0;
	if (c >= 0xf0 && c < 0xf8) {
		c &= 0x07;
		extra = 3;
	} else if (c >= 0xe0) {
		c &= 0x0f;
		extra = 2;
	} else if (c >= 0xc0) {
		c &= 0x1f;
		extra = 1;
	} else if (c >= 0x80)
		return 0xfffd;
	for (int k = 0; k < extra; k++) {
		if (i >= length || (p[i] & 0xc0) != 0x80)
			return 0xfffd;
		c = (c << 6) | (p[i++] & 0x3f);
	}
	return c;
}


static int
encode_utf8(uint32 c, char* out)
{
	if (c < 0x80) {
		out[0] = c;
		return 1;
	}
	if (c < 0x800) {
		out[0] = 0xc0 | (c >> 6);
		out[1] = 0x80 | (c & 0x3f);
		return 2;
	}
	if (c < 0x10000) {
		out[0] = 0xe0 | (c >> 12);
		out[1] = 0x80 | ((c >> 6) & 0x3f);
		out[2] = 0x80 | (c & 0x3f);
		return 3;
	}
	out[0] = 0xf0 | (c >> 18);
	out[1] = 0x80 | ((c >> 12) & 0x3f);
	out[2] = 0x80 | ((c >> 6) & 0x3f);
	out[3] = 0x80 | (c & 0x3f);
	return 4;
}


// Scripts written without spaces between words, where a line may break
// between any two characters. Hangul is written with spaces and is broken
// at them, like Latin.
static bool
breaks_anywhere(uint32 c)
{
	return (c >= 0x2e80 && c <= 0x303e)		// CJK radicals, punctuation
		|| (c >= 0x3040 && c <= 0x31ff)		// kana, bopomofo
		|| (c >= 0x3400 && c <= 0x4dbf)
		|| (c >= 0x4e00 && c <= 0x9fff)
		|| (c >= 0xf900 && c <= 0xfaff)
		|| (c >= 0xff00 && c <= 0xff60)		// full-width forms
		|| (c >= 0x20000 && c <= 0x2fa1f);
}


// Punctuation that must not start a line.
static bool
no_break_before(uint32 c)
{
	switch (c) {
		case ',': case '.': case ';': case ':': case '!': case '?':
		case ')': case ']': case '}': case '%':
		case 0x2019: case 0x201d: case 0x2026:
		case 0x3001: case 0x3002: case 0x3009: case 0x300b: case 0x300d:
		case 0x300f: case 0x3011: case 0xff01: case 0xff09: case 0xff0c:
		case 0xff0e: case 0xff1a: case 0xff1b: case 0xff1f:
		case 0x30fc: case 0x3005:
			return true;
	}
	return false;
}


// Punctuation that must not end a line.
static bool
no_break_after(uint32 c)
{
	switch (c) {
		case '(': case '[': case '{':
		case 0x2018: case 0x201c:
		case 0x3008: case 0x300a: case 0x300c: case 0x300e: case 0x3010:
		case 0xff08:
			return true;
	}
	return false;
}


// #pragma mark - fonts


// Turns a glyph's BShape into PDF path operators, y up. app_server hands
// TrueType's quadratic curves over as cubics with both control points on
// the quadratic one, which bulges the curve; those are converted exactly.
class OutlineWriter : public BShapeIterator {
public:
	OutlineWriter(MdBuffer& path)
		:
		fPath(path),
		fAny(false)
	{
		fBounds[0] = fBounds[1] = fBounds[2] = fBounds[3] = 0;
	}

	virtual status_t IterateMoveTo(BPoint* point)
	{
		_Point(*point);
		fPath.Append("m\n");
		fCurrent = *point;
		return B_OK;
	}

	virtual status_t IterateLineTo(int32 count, BPoint* points)
	{
		for (int32 i = 0; i < count; i++) {
			_Point(points[i]);
			fPath.Append("l\n");
			fCurrent = points[i];
		}
		return B_OK;
	}

	virtual status_t IterateBezierTo(int32 count, BPoint* points)
	{
		for (int32 i = 0; i < count; i++) {
			BPoint first = points[i * 3];
			BPoint second = points[i * 3 + 1];
			BPoint end = points[i * 3 + 2];
			if (first == second) {
				BPoint control = first;
				first = fCurrent + BPoint((control.x - fCurrent.x) * 2 / 3,
					(control.y - fCurrent.y) * 2 / 3);
				second = end + BPoint((control.x - end.x) * 2 / 3,
					(control.y - end.y) * 2 / 3);
			}
			_Point(first);
			_Point(second);
			_Point(end);
			fPath.Append("c\n");
			fCurrent = end;
		}
		return B_OK;
	}

	virtual status_t IterateClose()
	{
		fPath.Append("h\n");
		return B_OK;
	}

	const double* Bounds() const { return fBounds; }

private:
	void _Point(BPoint point)
	{
		double x = point.x;
		double y = -point.y;
		if (!fAny) {
			fBounds[0] = fBounds[2] = x;
			fBounds[1] = fBounds[3] = y;
			fAny = true;
		} else {
			if (x < fBounds[0]) fBounds[0] = x;
			if (y < fBounds[1]) fBounds[1] = y;
			if (x > fBounds[2]) fBounds[2] = x;
			if (y > fBounds[3]) fBounds[3] = y;
		}
		// Whole units of 1/1000 em are finer than any printer resolves.
		pdf_number(fPath, x, 0);
		fPath.Append(' ');
		pdf_number(fPath, y, 0);
		fPath.Append(' ');
	}

	MdBuffer&	fPath;
	BPoint		fCurrent;
	bool		fAny;
	double		fBounds[4];
};


// uint32 -> int32, open addressing; keys are never 0xffffffff.
class GlyphMap {
public:
	GlyphMap()
		:
		fKeys(NULL),
		fValues(NULL),
		fCount(0),
		fCapacity(0)
	{
		_Resize(1024);
	}

	~GlyphMap()
	{
		free(fKeys);
		free(fValues);
	}

	bool Find(uint32 key, int32& value) const
	{
		uint32 mask = fCapacity - 1;
		for (uint32 i = _Hash(key) & mask; ; i = (i + 1) & mask) {
			if (fKeys[i] == kEmpty)
				return false;
			if (fKeys[i] == key) {
				value = fValues[i];
				return true;
			}
		}
	}

	void Put(uint32 key, int32 value)
	{
		if ((fCount + 1) * 2 > fCapacity)
			_Resize(fCapacity * 2);
		uint32 mask = fCapacity - 1;
		for (uint32 i = _Hash(key) & mask; ; i = (i + 1) & mask) {
			if (fKeys[i] == kEmpty) {
				fKeys[i] = key;
				fValues[i] = value;
				fCount++;
				return;
			}
			if (fKeys[i] == key) {
				fValues[i] = value;
				return;
			}
		}
	}

private:
	static const uint32 kEmpty = 0xffffffff;

	static uint32 _Hash(uint32 key)
	{
		key ^= key >> 16;
		key *= 0x45d9f3b;
		key ^= key >> 16;
		return key;
	}

	void _Resize(uint32 capacity)
	{
		uint32* oldKeys = fKeys;
		int32* oldValues = fValues;
		uint32 oldCapacity = fCapacity;

		fKeys = (uint32*)malloc(capacity * sizeof(uint32));
		fValues = (int32*)malloc(capacity * sizeof(int32));
		memset(fKeys, 0xff, capacity * sizeof(uint32));
		fCapacity = capacity;
		fCount = 0;
		for (uint32 i = 0; i < oldCapacity; i++) {
			if (oldKeys[i] != kEmpty)
				Put(oldKeys[i], oldValues[i]);
		}
		free(oldKeys);
		free(oldValues);
	}

	uint32*		fKeys;
	int32*		fValues;
	uint32		fCount;
	uint32		fCapacity;
};


// The font files on the system, by the family and style names in them.
class FontCatalog {
public:
	FontCatalog()
		:
		fScanned(false)
	{
	}

	~FontCatalog()
	{
		for (int32 i = 0; i < fEntries.CountItems(); i++)
			delete (entry*)fEntries.ItemAt(i);
	}

	// The file, face and named instance (-1: none) app_server uses for
	// this family and style, as far as the names say.
	bool Find(const char* family, const char* style, BString& path,
		int32& face, int32& instance)
	{
		if (!fScanned) {
			fScanned = true;
			static const directory_which kDirectories[] = {
				B_USER_NONPACKAGED_FONTS_DIRECTORY,
				B_USER_FONTS_DIRECTORY,
				B_SYSTEM_NONPACKAGED_FONTS_DIRECTORY,
				B_SYSTEM_FONTS_DIRECTORY
			};
			for (size_t i = 0;
					i < sizeof(kDirectories) / sizeof(kDirectories[0]); i++) {
				BPath directory;
				if (find_directory(kDirectories[i], &directory) == B_OK)
					_Scan(directory.Path(), 0);
			}
		}

		// Names 1 and 2 go together, and 16 and 17: "Noto Sans Thin" has
		// "Noto Sans" as 16 but "Regular" as 2, and is not Noto Sans
		// Regular.
		for (int32 i = 0; i < fEntries.CountItems(); i++) {
			const entry* item = (const entry*)fEntries.ItemAt(i);
			if ((item->family.ICompare(family) == 0
					&& item->style.ICompare(style) == 0)
				|| (item->typographicFamily.ICompare(family) == 0
					&& item->typographicStyle.ICompare(style) == 0)) {
				path = item->path;
				face = item->face;
				instance = item->instance;
				return true;
			}
		}
		return false;
	}

private:
	struct entry {
		BString	path;
		int32	face;
		int32	instance;
		BString	family;
		BString	style;
		BString	typographicFamily;
		BString	typographicStyle;
	};

	void _Scan(const char* path, int32 depth)
	{
		DIR* directory = opendir(path);
		if (directory == NULL)
			return;
		struct dirent* item;
		while ((item = readdir(directory)) != NULL) {
			const char* name = item->d_name;
			if (name[0] == '.')
				continue;
			BString child(path);
			child << "/" << name;
			struct stat info;
			if (stat(child.String(), &info) != 0)
				continue;
			if (S_ISDIR(info.st_mode)) {
				if (depth < 4)
					_Scan(child.String(), depth + 1);
				continue;
			}
			BString file(name);
			if (!file.IEndsWith(".ttf") && !file.IEndsWith(".otf")
				&& !file.IEndsWith(".ttc") && !file.IEndsWith(".otc")) {
				continue;
			}
			FontFile font;
			if (!font.Open(child.String()))
				continue;
			for (int32 face = 0; face < font.CountFaces(); face++) {
				if (!font.SelectFace(face))
					continue;
				MdBuffer family, typographicFamily, text;
				font.GetName(1, family);
				font.GetName(16, typographicFamily);
				// A variable font with named instances is only listed by
				// them, as app_server does.
				int32 instances = font.CountInstances();
				for (int32 i = instances > 0 ? 0 : -1; i < instances; i++) {
					entry* record = new entry;
					record->path = child;
					record->face = face;
					record->instance = i;
					record->family = family.String();
					record->typographicFamily = typographicFamily.String();
					if (i >= 0) {
						font.GetInstanceName(i, text);
						record->style = text.String();
						record->typographicStyle = text.String();
					} else {
						font.GetName(2, text);
						record->style = text.String();
						font.GetName(17, text);
						record->typographicStyle = text.String();
					}
					fEntries.AddItem(record);
				}
			}
		}
		closedir(directory);
	}

	bool	fScanned;
	BList	fEntries;
};


// A font file embedded in the document, and the glyphs used from it: the
// file's glyph number for each of the PDF font's glyphs (CIDs) in order.
struct embedded_font {
	BString		path;
	int32		face;
	int32		instance;
	FontFile	file;
	pdf_font_info info;
	BString		name;		// info.name
	int32		font;		// in the PdfDocument, once a glyph is used
	int32*		glyphs;
	int32		count;
	int32		capacity;
};


// Maps (style, character) to a glyph in the document, picking the font
// that has the character.
class PdfFonts {
public:
	// refused lists the font files not to embed ("path:face:instance"),
	// and gets the ones Finish() could not cut down.
	PdfFonts(PdfDocument& document, bool embed, BStringList& refused)
		:
		fDocument(document),
		fRefused(refused),
		fSources(NULL),
		fCount(0),
		fCapacity(0),
		fHasFallback(false),
		fEmbed(embed)
	{
		for (int32 face = 0; face < kStyleCount * 2; face++) {
			fEmbedded[face] = NULL;
			fEmbeddedTried[face] = false;
		}
		for (int32 style = 0; style < kStyleCount; style++) {
			BFont font((style & kStyleMono) != 0
				? *be_fixed_font : *be_plain_font);
			_SetFace(font, style);
			fFaces[style] = font;
		}

		font_height height;
		BFont plain(*be_plain_font);
		plain.SetSize(kOutlineSize);
		plain.GetHeight(&height);
		fAscent = height.ascent / kOutlineSize;
		fDescent = height.descent / kOutlineSize;
		if (fAscent <= 0 || fDescent < 0) {
			fAscent = 0.95f;
			fDescent = 0.25f;
		}

		_FindFallbacks();
	}

	~PdfFonts()
	{
		free(fSources);
		for (int32 i = 0; i < fFiles.CountItems(); i++) {
			embedded_font* item = (embedded_font*)fFiles.ItemAt(i);
			free(item->glyphs);
			delete item;
		}
	}

	// Ascent and descent of the plain font, per point of size.
	float Ascent() const { return fAscent; }
	float Descent() const { return fDescent; }

	int32 Glyph(int32 style, uint32 code)
	{
		uint32 key = ((uint32)style << 21) | (code & 0x1fffff);
		int32 glyph;
		if (fByStyle.Find(key, glyph))
			return glyph;

		char utf8[5];
		encode_utf8(code, utf8);
		int32 face = style;
		if (fHasFallback && code > 0x20) {
			bool has = true;
			fFaces[style].GetHasGlyphs(utf8, 1, &has, false);
			if (!has) {
				bool fallbackHas = false;
				fFaces[kStyleCount + style].GetHasGlyphs(utf8, 1,
					&fallbackHas, false);
				if (fallbackHas)
					face = kStyleCount + style;
			}
		}

		uint32 faceKey = ((uint32)face << 21) | (code & 0x1fffff);
		if (!fByFace.Find(faceKey, glyph)) {
			float escapement = 0;
			fFaces[face].GetEscapements(utf8, 1, &escapement);
			double advance = escapement * 1000;

			// From the font file when it has the character with the same
			// advance app_server measured: then it is the same glyph.
			bool outline = true;
			embedded_font* file = _Embedded(face);
			int32 fileGlyph = file != NULL ? file->file.GlyphFor(code) : 0;
			if (fileGlyph > 0 && grow_array(file->glyphs, file->count,
					file->capacity)) {
				double fileAdvance = file->file.Advance(fileGlyph) * 1000.0
					/ file->file.UnitsPerEm();
				if (fabs(fileAdvance - advance) <= 2.0 && file->font < 0)
					file->font = fDocument.AddFont(file->info);
				if (fabs(fileAdvance - advance) <= 2.0 && file->font >= 0) {
					glyph = fDocument.AddFontGlyph(file->font, code, advance);
					file->glyphs[file->count++] = fileGlyph;
					outline = false;
				}
			}
			if (outline)
				glyph = fDocument.AddGlyph(code, advance);

			// Glyph i of the document is source i here: every glyph is
			// added through this class.
			if (grow_array(fSources, fCount, fCapacity)) {
				fSources[fCount].face = face;
				fSources[fCount].code = code;
				fSources[fCount].outline = outline;
				fCount++;
			}
			fByFace.Put(faceKey, glyph);
		}
		fByStyle.Put(key, glyph);
		return glyph;
	}

	// Width of a glyph at a size, in points.
	float Advance(int32 glyph, float size) const
	{
		return fDocument.GlyphAdvance(glyph) * size / 1000;
	}

	// Fetches the outlines of every glyph drawn as one and hands them to
	// the document, a face at a time, and the font files cut down to the
	// glyphs used. False when a font file could not be cut down after all.
	bool Finish()
	{
		bool ok = true;
		for (int32 i = 0; i < fFiles.CountItems(); i++) {
			embedded_font* item = (embedded_font*)fFiles.ItemAt(i);
			if (item->count == 0 || item->font < 0)
				continue;
			// Glyph 0 of the subset is the file's .notdef, then glyph i is
			// the PDF font's CID i.
			int* glyphs = new int[item->count + 1];
			glyphs[0] = 0;
			for (int32 k = 0; k < item->count; k++)
				glyphs[k + 1] = item->glyphs[k];
			MdBuffer program;
			if (item->file.Subset(glyphs, item->count + 1, program)) {
				fDocument.SetFontProgram(item->font, program.String(),
					program.Length(), item->file.SubsetIsCff());
			} else {
				fRefused.Add(_Key(item->path, item->face, item->instance));
				ok = false;
			}
			delete[] glyphs;
			item->file.Close();
		}

		for (int32 face = 0; face < kStyleCount * 2; face++) {
			int32 start = 0;
			while (start < fCount) {
				// app_server answers in one message of at most 64 KB and
				// never answers at all when the shapes do not fit, so a few
				// glyphs at a time: a dense CJK outline takes some 5 KB.
				int32 indices[kShapesPerCall];
				int32 count = 0;
				BString text;
				int32 i = start;
				for (; i < fCount && count < kShapesPerCall; i++) {
					if (fSources[i].face != face || !fSources[i].outline)
						continue;
					char utf8[5];
					int length = encode_utf8(fSources[i].code, utf8);
					text.Append(utf8, length);
					indices[count++] = i;
				}
				start = i;
				if (count == 0)
					continue;

				// The caller provides the shapes for the outlines.
				BShape* shapes[kShapesPerCall];
				for (int32 k = 0; k < count; k++)
					shapes[k] = new BShape;
				fFaces[face].GetGlyphShapes(text.String(), count, shapes);
				for (int32 k = 0; k < count; k++) {
					if (shapes[k] == NULL)
						continue;
					MdBuffer path;
					OutlineWriter writer(path);
					writer.Iterate(shapes[k]);
					const double* bounds = writer.Bounds();
					fDocument.SetGlyphOutline(indices[k], path.String(),
						bounds[0], bounds[1], bounds[2], bounds[3]);
					delete shapes[k];
				}
			}
		}
		return ok;
	}

private:
	static void _SetFace(BFont& font, int32 style)
	{
		uint16 face = 0;
		if ((style & kStyleBold) != 0)
			face |= B_BOLD_FACE;
		if ((style & kStyleItalic) != 0)
			face |= B_ITALIC_FACE;
		font.SetFace(face != 0 ? face : (uint16)B_REGULAR_FACE);
		font.SetSize(kOutlineSize);
	}

	// A family that has Hangul, for everything the user's fonts lack: one
	// whose name says Korean if there is one, else any CJK family. A
	// monospaced one is preferred for code when there is one.
	void _FindFallbacks()
	{
		// U+D55C HANGUL SYLLABLE HAN
		static const char* const kProbe = "\xed\x95\x9c";

		font_family plain;
		font_family mono;
		int32 plainScore = -1;
		int32 monoScore = -1;

		int32 count = count_font_families();
		for (int32 i = 0; i < count; i++) {
			font_family family;
			uint32 flags = 0;
			if (get_font_family(i, &family, &flags) != B_OK)
				continue;
			BFont font;
			if (font.SetFamilyAndStyle(family, NULL) != B_OK)
				continue;
			bool has = false;
			font.GetHasGlyphs(kProbe, 1, &has, false);
			if (!has)
				continue;

			BString name(family);
			int32 score = 1;
			if (name.IFindFirst("CJK") >= 0)
				score += 2;
			if (name.IFindFirst("KR") >= 0 || name.IFindFirst("Korean") >= 0
				|| name.IFindFirst("Gothic") >= 0) {
				score += 4;
			}
			bool isMono = name.IFindFirst("Mono") >= 0
				|| (flags & B_IS_FIXED) != 0;
			if (isMono) {
				if (score > monoScore) {
					monoScore = score;
					strlcpy(mono, family, sizeof(font_family));
				}
			} else if (score > plainScore) {
				plainScore = score;
				strlcpy(plain, family, sizeof(font_family));
			}
		}
		if (plainScore < 0 && monoScore < 0)
			return;
		if (plainScore < 0)
			strlcpy(plain, mono, sizeof(font_family));
		if (monoScore < 0)
			strlcpy(mono, plain, sizeof(font_family));

		for (int32 style = 0; style < kStyleCount; style++) {
			BFont font;
			font.SetFamilyAndStyle((style & kStyleMono) != 0 ? mono : plain,
				NULL);
			_SetFace(font, style);
			fFaces[kStyleCount + style] = font;
		}
		fHasFallback = true;
	}

	static BString _Key(const BString& path, int32 face, int32 instance)
	{
		BString key(path);
		key << ":" << face << ":" << instance;
		return key;
	}

	// The font file behind a face, when it can be embedded as it is: one
	// FontFile can cut down, and the style asked for rather than one
	// app_server makes bold or slanted itself.
	embedded_font* _Embedded(int32 face)
	{
		if (!fEmbed)
			return NULL;
		if (fEmbeddedTried[face])
			return fEmbedded[face];
		fEmbeddedTried[face] = true;

		font_family family;
		font_style style;
		fFaces[face].GetFamilyAndStyle(&family, &style);
		BString path;
		int32 index;
		int32 instance;
		if (!fCatalog.Find(family, style, path, index, instance)
			|| fRefused.HasString(_Key(path, index, instance))) {
			return NULL;
		}

		for (int32 i = 0; i < fFiles.CountItems(); i++) {
			embedded_font* item = (embedded_font*)fFiles.ItemAt(i);
			if (item->path == path && item->face == index
				&& item->instance == instance) {
				fEmbedded[face] = item;
				return item;
			}
		}

		embedded_font* item = new embedded_font;
		item->path = path;
		item->face = index;
		item->instance = instance;
		item->font = -1;
		item->glyphs = NULL;
		item->count = 0;
		item->capacity = 0;
		FontFile& file = item->file;
		int32 styleBits = face % kStyleCount;
		if (!file.Open(path.String()) || !file.SelectFace(index)
			|| !file.SetInstance(instance) || !file.CanSubset()
			|| ((styleBits & kStyleBold) != 0 && !file.IsBold())
			|| ((styleBits & kStyleItalic) != 0 && !file.IsItalic())) {
			delete item;
			return NULL;
		}

		MdBuffer name;
		if (!file.GetPostScriptName(name) || name.Length() == 0) {
			BString made(family);
			made << "-" << style;
			made.RemoveAll(" ");
			name.Append(made.String());
		}
		double scale = 1000.0 / file.UnitsPerEm();
		item->name = name.String();
		pdf_font_info& info = item->info;
		info.name = item->name.String();
		info.ascent = file.Ascender() * scale;
		info.descent = file.Descender() * scale;
		info.capHeight = file.CapHeight() * scale;
		for (int32 i = 0; i < 4; i++)
			info.bounds[i] = file.BoundingBox()[i] * scale;
		info.italicAngle = file.ItalicAngle();
		info.weight = file.Weight();
		info.fixedPitch = file.IsFixedPitch();
		info.italic = file.IsItalic();
		fFiles.AddItem(item);
		fEmbedded[face] = item;
		return item;
	}

	PdfDocument&	fDocument;
	BStringList&	fRefused;
	BFont			fFaces[kStyleCount * 2];
	GlyphMap		fByStyle;
	GlyphMap		fByFace;
	struct source {
		int32	face;
		uint32	code;
		bool	outline;	// drawn from app_server's outline (Type 3)
	};

	FontCatalog		fCatalog;
	BList			fFiles;
	embedded_font*	fEmbedded[kStyleCount * 2];
	bool			fEmbeddedTried[kStyleCount * 2];

	source*			fSources;
	int32			fCount;
	int32			fCapacity;
	bool			fHasFallback;
	bool			fEmbed;
	float			fAscent;
	float			fDescent;
};


// #pragma mark - inline text


struct pdf_run {
	int32		style;
	float		size;
	pdf_color	color;
	bool		underline;
	bool		box;		// inline code: a shaded box behind it
	BString		url;
};


enum {
	kCharSpace = 1,
	kCharNewline = 2,
	kCharWide = 4
};

struct pdf_char {
	int32		glyph;
	int32		run;
	uint32		code;
	float		advance;
	uint32		flags;
};


// A paragraph's (or a table cell's) text as glyphs, ready to be broken
// into lines.
class Inline {
public:
	Inline()
		:
		fChars(NULL),
		fCount(0),
		fCapacity(0)
	{
	}

	~Inline()
	{
		Clear();
		free(fChars);
	}

	void Clear()
	{
		fCount = 0;
		for (int32 i = 0; i < fRuns.CountItems(); i++)
			delete (pdf_run*)fRuns.ItemAt(i);
		fRuns.MakeEmpty();
	}

	bool IsEmpty() const { return fCount == 0; }
	int32 Count() const { return fCount; }
	const pdf_char& Char(int32 i) const { return fChars[i]; }
	const pdf_run& Run(int32 i) const { return *(pdf_run*)fRuns.ItemAt(i); }

	void Append(const char* text, size_t length, const pdf_run& style,
		PdfFonts& fonts)
	{
		int32 run = _RunFor(style);
		size_t i = 0;
		while (i < length) {
			uint32 code = decode_utf8(text, length, i);
			if (code == '\t') {
				for (int k = 0; k < 4; k++)
					_Add(' ', run, style, fonts);
				continue;
			}
			if (code == '\r')
				continue;
			_Add(code, run, style, fonts);
		}
	}

	void AppendNewline(const pdf_run& style)
	{
		if (!grow_array(fChars, fCount, fCapacity))
			return;
		pdf_char& c = fChars[fCount++];
		c.glyph = -1;
		c.run = _RunFor(style);
		c.code = '\n';
		c.advance = 0;
		c.flags = kCharNewline;
	}

	// The largest size in [start, end), or the first run's.
	float Size(int32 start, int32 end, float fallback) const
	{
		float size = 0;
		for (int32 i = start; i < end; i++) {
			float s = Run(fChars[i].run).size;
			if (s > size)
				size = s;
		}
		if (size == 0) {
			if (start < fCount)
				size = Run(fChars[start].run).size;
			else if (fRuns.CountItems() > 0)
				size = Run(fRuns.CountItems() - 1).size;
			else
				size = fallback;
		}
		return size;
	}

	float Width(int32 start, int32 end) const
	{
		float width = 0;
		for (int32 i = start; i < end; i++)
			width += fChars[i].advance;
		return width;
	}

	// The widest stretch a line cannot be broken in.
	float LongestWord() const
	{
		float longest = 0;
		float width = 0;
		for (int32 i = 0; i < fCount; i++) {
			if (i > 0 && BreakBefore(i))
				width = 0;
			if ((fChars[i].flags & (kCharSpace | kCharNewline)) != 0) {
				width = 0;
				continue;
			}
			width += fChars[i].advance;
			if (width > longest)
				longest = width;
		}
		return longest;
	}

	// Whether a line may start at character i.
	bool BreakBefore(int32 i) const
	{
		const pdf_char& previous = fChars[i - 1];
		const pdf_char& current = fChars[i];
		if ((current.flags & kCharSpace) != 0)
			return false;
		if ((previous.flags & kCharSpace) != 0)
			return true;
		if (((previous.flags | current.flags) & kCharWide) != 0)
			return !no_break_before(current.code)
				&& !no_break_after(previous.code);
		return false;
	}

private:
	int32 _RunFor(const pdf_run& style)
	{
		int32 count = fRuns.CountItems();
		if (count > 0) {
			const pdf_run& last = Run(count - 1);
			if (last.style == style.style && last.size == style.size
				&& last.color.red == style.color.red
				&& last.color.green == style.color.green
				&& last.color.blue == style.color.blue
				&& last.underline == style.underline
				&& last.box == style.box && last.url == style.url) {
				return count - 1;
			}
		}
		fRuns.AddItem(new pdf_run(style));
		return count;
	}

	void _Add(uint32 code, int32 run, const pdf_run& style, PdfFonts& fonts)
	{
		if (code < 0x20 && code != '\n')
			return;
		if (code == 0xa0)
			code = ' ';
		if (!grow_array(fChars, fCount, fCapacity))
			return;
		pdf_char& c = fChars[fCount++];
		c.run = run;
		c.code = code;
		c.flags = 0;
		if (code == '\n') {
			c.glyph = -1;
			c.advance = 0;
			c.flags = kCharNewline;
			return;
		}
		c.glyph = fonts.Glyph(style.style, code);
		c.advance = fonts.Advance(c.glyph, style.size);
		if (code == ' ')
			c.flags |= kCharSpace;
		if (breaks_anywhere(code))
			c.flags |= kCharWide;
	}

	pdf_char*	fChars;
	int32		fCount;
	int32		fCapacity;
	BList		fRuns;
};


struct pdf_line {
	int32	start;
	int32	end;
	float	width;
	float	size;
};


// Greedy line breaking. With preserve (code), spaces at the start of a line
// are kept and lines are only broken where they do not fit.
static int32
break_lines(const Inline& text, float width, bool preserve, pdf_line*& lines,
	int32& capacity, float fallbackSize)
{
	int32 count = 0;
	int32 i = 0;
	int32 total = text.Count();
	bool first = true;
	while (i < total || first) {
		if (!preserve && !first) {
			while (i < total && (text.Char(i).flags & kCharSpace) != 0)
				i++;
		}
		first = false;

		int32 start = i;
		int32 end = total;
		int32 next = total;
		int32 lastBreak = -1;
		float lineWidth = 0;
		int32 j = start;
		for (; j < total; j++) {
			const pdf_char& c = text.Char(j);
			if ((c.flags & kCharNewline) != 0) {
				end = j;
				next = j + 1;
				break;
			}
			if (j > start && text.BreakBefore(j))
				lastBreak = j;
			// A little slack: a table column is made exactly as wide as its
			// widest text, and x87 rounding must not wrap that.
			if ((c.flags & kCharSpace) == 0 && j > start
				&& lineWidth + c.advance > width + 0.05f) {
				if (lastBreak > start) {
					end = lastBreak;
					next = lastBreak;
				} else {
					end = j;
					next = j;
				}
				break;
			}
			lineWidth += c.advance;
		}

		if (!preserve) {
			while (end > start && (text.Char(end - 1).flags & kCharSpace) != 0)
				end--;
		}

		if (!grow_array(lines, count, capacity))
			break;
		pdf_line& line = lines[count++];
		line.start = start;
		line.end = end;
		line.width = text.Width(start, end);
		line.size = text.Size(start, end, fallbackSize);

		if (next <= i && next < total)
			next = i + 1;
		i = next;
		// A newline at the very end ends the text; it starts no line.
		if (i >= total)
			break;
	}
	return count;
}


// #pragma mark - images


// Loads an image with the Translation Kit and turns it into RGB (and alpha
// when it has any), scaled down to at most maxWidth pixels across.
static bool
load_image(const char* path, int32 maxWidth, int32& width, int32& height,
	int32& sourceWidthOut, unsigned char*& rgb, unsigned char*& alpha)
{
	rgb = NULL;
	alpha = NULL;
	BBitmap* source = BTranslationUtils::GetBitmap(path);
	if (source == NULL || !source->IsValid()) {
		delete source;
		return false;
	}

	color_space space = source->ColorSpace();
	bool hasAlpha = space == B_RGBA32;
	BBitmap* bitmap = source;
	if (space != B_RGB32 && space != B_RGBA32) {
		bitmap = new BBitmap(source->Bounds(), B_RGBA32);
		if (bitmap->InitCheck() != B_OK
			|| bitmap->ImportBits(source) != B_OK) {
			delete bitmap;
			delete source;
			return false;
		}
		hasAlpha = true;
	}

	int32 sourceWidth = bitmap->Bounds().IntegerWidth() + 1;
	int32 sourceHeight = bitmap->Bounds().IntegerHeight() + 1;
	int32 bytesPerRow = bitmap->BytesPerRow();
	const uint8* bits = (const uint8*)bitmap->Bits();

	sourceWidthOut = sourceWidth;
	width = sourceWidth;
	height = sourceHeight;
	if (maxWidth > 0 && width > maxWidth) {
		width = maxWidth;
		height = (int32)((int64)sourceHeight * maxWidth / sourceWidth);
		if (height < 1)
			height = 1;
	}

	rgb = (unsigned char*)malloc((size_t)width * height * 3);
	unsigned char* mask = (unsigned char*)malloc((size_t)width * height);
	bool anyAlpha = false;
	if (rgb != NULL && mask != NULL) {
		// A box filter over the source pixels that fall on each target one.
		for (int32 y = 0; y < height; y++) {
			int32 y0 = (int32)((int64)y * sourceHeight / height);
			int32 y1 = (int32)((int64)(y + 1) * sourceHeight / height);
			if (y1 <= y0)
				y1 = y0 + 1;
			for (int32 x = 0; x < width; x++) {
				int32 x0 = (int32)((int64)x * sourceWidth / width);
				int32 x1 = (int32)((int64)(x + 1) * sourceWidth / width);
				if (x1 <= x0)
					x1 = x0 + 1;
				uint32 sum[4] = { 0, 0, 0, 0 };
				uint32 n = 0;
				for (int32 sy = y0; sy < y1; sy++) {
					const uint8* row = bits + sy * bytesPerRow;
					for (int32 sx = x0; sx < x1; sx++) {
						const uint8* p = row + sx * 4;
						sum[0] += p[2];
						sum[1] += p[1];
						sum[2] += p[0];
						sum[3] += hasAlpha ? p[3] : 255;
						n++;
					}
				}
				size_t o = (size_t)y * width + x;
				rgb[o * 3] = sum[0] / n;
				rgb[o * 3 + 1] = sum[1] / n;
				rgb[o * 3 + 2] = sum[2] / n;
				mask[o] = sum[3] / n;
				if (mask[o] != 255)
					anyAlpha = true;
			}
		}
	}

	if (bitmap != source)
		delete bitmap;
	delete source;

	if (rgb == NULL || mask == NULL) {
		free(rgb);
		free(mask);
		rgb = NULL;
		return false;
	}
	if (anyAlpha)
		alpha = mask;
	else
		free(mask);
	return true;
}


// #pragma mark - layout


struct table_cell {
	Inline*	text;
	int32	align;
};


class PdfLayout : public MdRenderer {
public:
	PdfLayout(PdfDocument& document, PdfFonts& fonts,
		const pdf_export_options& options)
		:
		fDocument(document),
		fFonts(fonts),
		fOptions(options),
		fPage(-1),
		fContent(NULL),
		fY(kMarginTop),
		fSpace(0),
		fLines(NULL),
		fLineCapacity(0),
		fNestCount(0),
		fListDepth(0),
		fMarkerPending(false),
		fHeading(0),
		fCodeBlock(false),
		fBold(0),
		fItalic(0),
		fCode(0),
		fLink(0),
		fTight(false),
		fFirstPage(-1),
		fFirstTop(0),
		fInTable(false),
		fTableHeader(false),
		fTarget(&fText)
	{
		for (int32 i = 0; i < kMaxNest; i++) {
			fBarBottom[i] = -1;
			fBarPage[i] = -1;
		}
	}

	~PdfLayout()
	{
		_ClearTable();
		free(fLines);
	}

	// Page numbers, once the page count is known.
	void Finish()
	{
		if (fPage < 0)
			_NewPage();
		int32 pages = fDocument.CountPages();
		for (int32 page = 0; page < pages; page++) {
			char label[32];
			snprintf(label, sizeof(label), "%" B_PRId32 " / %" B_PRId32,
				page + 1, pages);
			Inline text;
			pdf_run style = _PlainRun(kBaseSize * 0.8f, kFooterInk);
			text.Append(label, strlen(label), style, fFonts);
			float width = text.Width(0, text.Count());
			fContent = &fDocument.PageContent(page);
			pdf_line line;
			line.start = 0;
			line.end = text.Count();
			line.width = width;
			line.size = style.size;
			_DrawLine(text, line, (kPageWidth - width) / 2,
				kPageHeight - kMarginBottom / 2 - style.size, style.size,
				page);
		}
	}

	virtual void BeginBlock(md_block_type type, const md_block_info& info)
	{
		if (fInTable) {
			switch (type) {
				case MD_TABLE_HEAD:
					fTableHeader = true;
					break;
				case MD_TABLE_BODY:
					fTableHeader = false;
					break;
				case MD_TABLE_ROW:
					fRows.AddItem(new BList);
					fRowIsHeader.AddItem((void*)(addr_t)fTableHeader);
					break;
				case MD_TABLE_CELL:
				{
					BList* row = (BList*)fRows.LastItem();
					table_cell* cell = new table_cell;
					cell->text = new Inline;
					cell->align = info.align;
					if (row != NULL)
						row->AddItem(cell);
					else {
						delete cell->text;
						delete cell;
						break;
					}
					fTarget = cell->text;
					break;
				}
				default:
					break;
			}
			return;
		}

		switch (type) {
			case MD_PARAGRAPH:
				fTight = info.tight && fListDepth > 0;
				_Space(fTight ? kBaseSize * 0.2f : kBaseSize * 0.8f);
				break;

			case MD_HEADING:
				fHeading = info.level;
				fHeadingText = "";
				_Space(kBaseSize * (info.level <= 2 ? 1.5f : 1.15f));
				break;

			case MD_CODE_BLOCK:
				fCodeBlock = true;
				_Space(kBaseSize * 0.8f);
				break;

			case MD_QUOTE:
				_FlushPendingMarker();
				_Space(kBaseSize * 0.8f);
				_Push(true, kBaseSize * 1.4f);
				break;

			case MD_LIST:
				_FlushPendingMarker();
				_Space(fListDepth > 0 ? kBaseSize * 0.2f : kBaseSize * 0.8f);
				if (fListDepth < kMaxNest) {
					fLists[fListDepth].ordered = info.ordered;
					fLists[fListDepth].number = info.start;
					fLists[fListDepth].tight = info.tight;
				}
				fListDepth++;
				_Push(false, kBaseSize * (info.ordered ? 2.0f : 1.7f));
				break;

			case MD_LIST_ITEM:
			{
				int32 top = fListDepth - 1;
				bool tight = top >= 0 && top < kMaxNest
					? fLists[top].tight : true;
				_Space(tight ? kBaseSize * 0.2f : kBaseSize * 0.6f);
				fMarkerPending = true;
				fMarkerDepth = fListDepth;
				fMarkerTask = info.task;
				fMarkerText = "";
				if (top >= 0 && top < kMaxNest && fLists[top].ordered) {
					fMarkerText << fLists[top].number++ << ".";
				}
				break;
			}

			case MD_RULE:
			{
				_FlushPendingMarker();
				_Space(kBaseSize * 0.8f);
				float top = _Place(kBaseSize, 0);
				float y = top + kBaseSize / 2;
				_StrokeLine(_Left(), y, _Right(), y, 0.75f, kRuleInk);
				fSpace = kBaseSize * 0.8f;
				break;
			}

			case MD_TABLE:
				_FlushPendingMarker();
				_Space(kBaseSize * 0.9f);
				fInTable = true;
				fTableHeader = false;
				break;

			default:
				break;
		}
	}

	virtual void EndBlock(md_block_type type, const md_block_info&)
	{
		switch (type) {
			case MD_TABLE_CELL:
				fTarget = &fText;
				return;
			case MD_TABLE:
				_FlushTable();
				fInTable = false;
				fTarget = &fText;
				fSpace = kBaseSize * 0.9f;
				return;
			default:
				break;
		}
		if (fInTable)
			return;

		switch (type) {
			case MD_PARAGRAPH:
				_FlushText(1.5f, 0);
				fSpace = fTight ? kBaseSize * 0.2f : kBaseSize * 0.8f;
				break;

			case MD_HEADING:
			{
				float size = _HeadingSize(fHeading);
				// Keep a heading with at least two lines of what follows.
				_FlushText(1.3f, kBaseSize * 1.5f * 2 + kBaseSize);
				_MarkHeading();
				if (fHeading <= 2) {
					float y = fY + size * 0.15f;
					_StrokeLine(_Left(), y, _Right(), y, 0.6f, kRuleInk);
					fY = y + 0.6f;
				}
				fSpace = kBaseSize * 0.6f;
				fHeading = 0;
				break;
			}

			case MD_CODE_BLOCK:
				_FlushCode();
				fCodeBlock = false;
				fSpace = kBaseSize * 0.8f;
				break;

			case MD_QUOTE:
				_FlushText(1.5f, 0);
				_Pop();
				fSpace = kBaseSize * 0.8f;
				break;

			case MD_LIST_ITEM:
				_FlushText(1.5f, 0);
				_FlushPendingMarker();
				break;

			case MD_LIST:
				fListDepth--;
				_Pop();
				fSpace = fListDepth > 0 ? kBaseSize * 0.2f : kBaseSize * 0.8f;
				break;

			default:
				break;
		}
	}

	virtual void Text(const char* text, size_t length)
	{
		if (fHeading > 0 && !fInTable)
			fHeadingText.Append(text, length);
		pdf_run style = _Style();
		if (!fCodeBlock) {
			fTarget->Append(text, length, style, fFonts);
			return;
		}
		size_t start = 0;
		for (size_t i = 0; i <= length; i++) {
			if (i < length && text[i] != '\n')
				continue;
			if (i > start)
				fTarget->Append(text + start, i - start, style, fFonts);
			if (i < length)
				fTarget->AppendNewline(style);
			start = i + 1;
		}
	}

	virtual void BeginSpan(md_span_type type, const char* url,
		size_t urlLength, const char*, size_t)
	{
		switch (type) {
			case MD_EMPHASIS: fItalic++; break;
			case MD_STRONG: fBold++; break;
			case MD_CODE: fCode++; break;
			case MD_LINK:
				fLink++;
				fUrl.SetTo(url != NULL ? url : "", urlLength);
				// "#name" goes to the heading with that anchor, however the
				// link spells it.
				if (urlLength > 1 && url[0] == '#') {
					BString decoded;
					_DecodePercent(url + 1, urlLength - 1, decoded);
					MdBuffer anchor;
					md_heading_anchor(decoded.String(), decoded.Length(),
						anchor);
					fUrl = "#";
					fUrl << anchor.String();
				}
				break;
		}
	}

	virtual void EndSpan(md_span_type type)
	{
		switch (type) {
			case MD_EMPHASIS: fItalic--; break;
			case MD_STRONG: fBold--; break;
			case MD_CODE: fCode--; break;
			case MD_LINK:
				fLink--;
				if (fLink == 0)
					fUrl = "";
				break;
		}
	}

	virtual void Image(const char* source, size_t sourceLength,
		const char* alt, size_t altLength, const char*, size_t)
	{
		BString path;
		bool local = false;
		MdBuffer file;
		if (md_url_to_path(source, sourceLength, file)) {
			MdBuffer absolute;
			if (file.String()[0] == '/') {
				md_join_path(NULL, file.String(), absolute);
				local = true;
			} else if (fOptions.directory != NULL
				&& fOptions.directory[0] != '\0') {
				md_join_path(fOptions.directory, file.String(), absolute);
				local = true;
			}
			path = absolute.String();
		}

		if (local && !fInTable && _PlaceImage(path.String()))
			return;

		// Not shown: a placeholder in words.
		BString label("[");
		label << fOptions.imageWord;
		if (altLength > 0) {
			label << ": ";
			label.Append(alt, altLength);
		}
		if (local)
			label << " \xe2\x80\x94 " << fOptions.missingWord;
		label << "]";
		pdf_run style = _Style();
		style.style |= kStyleItalic;
		style.color = kQuoteInk;
		fTarget->Append(label.String(), label.Length(), style, fFonts);
	}

	virtual void LineBreak(bool hard)
	{
		if (hard && !fInTable)
			fTarget->AppendNewline(_Style());
		else
			Text(" ", 1);
	}

private:
	static const int32 kMaxNest = 32;

	struct list_state {
		bool	ordered;
		int32	number;
		bool	tight;
	};

	struct nest {
		bool	quote;
		float	x;		// where it starts
		float	width;
	};

	static float _HeadingSize(int32 level)
	{
		static const float kScale[6] = { 1.75f, 1.4f, 1.2f, 1.05f, 1.0f,
			0.95f };
		if (level < 1 || level > 6)
			return kBaseSize;
		return kBaseSize * kScale[level - 1];
	}

	pdf_run _PlainRun(float size, pdf_color color)
	{
		pdf_run run;
		run.style = 0;
		run.size = size;
		run.color = color;
		run.underline = false;
		run.box = false;
		return run;
	}

	pdf_run _Style()
	{
		bool code = fCodeBlock || fCode > 0;
		int32 quotes = 0;
		for (int32 i = 0; i < fNestCount; i++) {
			if (fNest[i].quote)
				quotes++;
		}

		pdf_run run;
		run.style = 0;
		if (code)
			run.style |= kStyleMono;
		if (fBold > 0 || fHeading > 0 || (fInTable && fTableHeader))
			run.style |= kStyleBold;
		if (fItalic > 0)
			run.style |= kStyleItalic;

		run.size = kBaseSize;
		if (fHeading > 0)
			run.size = _HeadingSize(fHeading);
		if (code)
			run.size *= 0.9f;

		run.color = quotes > 0 ? kQuoteInk : kInk;
		run.underline = false;
		run.box = fCode > 0 && !fCodeBlock;
		if (fLink > 0) {
			run.color = kLinkInk;
			run.underline = true;
			run.url = fUrl;
		}
		return run;
	}

	float _Left() const
	{
		float left = kMarginSide;
		for (int32 i = 0; i < fNestCount; i++)
			left += fNest[i].width;
		return left;
	}

	float _Right() const
	{
		return kPageWidth - kMarginSide;
	}

	void _Push(bool quote, float width)
	{
		if (fNestCount < kMaxNest) {
			fNest[fNestCount].quote = quote;
			fNest[fNestCount].x = _Left();
			fNest[fNestCount].width = width;
			fBarBottom[fNestCount] = -1;
		}
		fNestCount++;
	}

	void _Pop()
	{
		if (fNestCount > 0)
			fNestCount--;
		if (fNestCount < kMaxNest)
			fBarBottom[fNestCount] = -1;
	}

	void _Space(float space)
	{
		if (space > fSpace)
			fSpace = space;
	}

	void _NewPage()
	{
		fPage = fDocument.AddPage();
		fContent = &fDocument.PageContent(fPage);
		fY = kMarginTop;
	}

	// Reserves height on the page, after the pending space unless this is
	// the top of a page, starting a new page when it does not fit. keep is
	// room that must be left below it as well. Returns the top.
	float _Place(float height, float keep)
	{
		if (fPage < 0)
			_NewPage();
		float space = fY <= kMarginTop + 0.01f ? 0 : fSpace;
		if (fY + space + height + keep > kPageHeight - kMarginBottom
			&& fY > kMarginTop + 0.01f) {
			_NewPage();
			space = 0;
		}
		float top = fY + space;
		fY = top + height;
		fSpace = 0;
		return top;
	}

	// PDF's y runs up from the bottom of the page.
	static float _Y(float top) { return kPageHeight - top; }

	void _Color(const pdf_color& color, bool stroke)
	{
		pdf_number(*fContent, color.red, 3);
		fContent->Append(' ');
		pdf_number(*fContent, color.green, 3);
		fContent->Append(' ');
		pdf_number(*fContent, color.blue, 3);
		fContent->Append(stroke ? " RG\n" : " rg\n");
	}

	void _FillRect(float left, float top, float right, float bottom,
		const pdf_color& color)
	{
		_Color(color, false);
		pdf_number(*fContent, left);
		fContent->Append(' ');
		pdf_number(*fContent, _Y(bottom));
		fContent->Append(' ');
		pdf_number(*fContent, right - left);
		fContent->Append(' ');
		pdf_number(*fContent, bottom - top);
		fContent->Append(" re f\n");
	}

	void _StrokeLine(float x1, float y1, float x2, float y2, float width,
		const pdf_color& color)
	{
		_Color(color, true);
		pdf_number(*fContent, width);
		fContent->Append(" w ");
		pdf_number(*fContent, x1);
		fContent->Append(' ');
		pdf_number(*fContent, _Y(y1));
		fContent->Append(" m ");
		pdf_number(*fContent, x2);
		fContent->Append(' ');
		pdf_number(*fContent, _Y(y2));
		fContent->Append(" l S\n");
	}

	void _Circle(float cx, float cy, float r, bool fill,
		const pdf_color& color)
	{
		// Four Bézier quarters.
		const float k = 0.5523f * r;
		float y = _Y(cy);
		_Color(color, !fill);
		MdBuffer& c = *fContent;
		if (!fill)
			c.Append("0.6 w ");
		pdf_number(c, cx + r); c.Append(' '); pdf_number(c, y); c.Append(" m ");
		pdf_number(c, cx + r); c.Append(' '); pdf_number(c, y + k); c.Append(' ');
		pdf_number(c, cx + k); c.Append(' '); pdf_number(c, y + r); c.Append(' ');
		pdf_number(c, cx); c.Append(' '); pdf_number(c, y + r); c.Append(" c ");
		pdf_number(c, cx - k); c.Append(' '); pdf_number(c, y + r); c.Append(' ');
		pdf_number(c, cx - r); c.Append(' '); pdf_number(c, y + k); c.Append(' ');
		pdf_number(c, cx - r); c.Append(' '); pdf_number(c, y); c.Append(" c ");
		pdf_number(c, cx - r); c.Append(' '); pdf_number(c, y - k); c.Append(' ');
		pdf_number(c, cx - k); c.Append(' '); pdf_number(c, y - r); c.Append(' ');
		pdf_number(c, cx); c.Append(' '); pdf_number(c, y - r); c.Append(" c ");
		pdf_number(c, cx + k); c.Append(' '); pdf_number(c, y - r); c.Append(' ');
		pdf_number(c, cx + r); c.Append(' '); pdf_number(c, y - k); c.Append(' ');
		pdf_number(c, cx + r); c.Append(' '); pdf_number(c, y); c.Append(" c ");
		c.Append(fill ? "f\n" : "S\n");
	}

	// The baseline of a line of the given height and (largest) size.
	float _Baseline(float top, float height, float size) const
	{
		float ascent = fFonts.Ascent() * size;
		float descent = fFonts.Descent() * size;
		return top + (height - ascent - descent) / 2 + ascent;
	}

	// Draws characters [start, end) with the left edge at x; boxes behind
	// inline code first, then the text, then underlines and links.
	void _DrawLine(const Inline& text, const pdf_line& line, float x,
		float top, float height, int32 page)
	{
		if (line.end <= line.start)
			return;
		float baseline = _Baseline(top, height, line.size);
		float pdfBaseline = _Y(baseline);
		MdBuffer& c = *fContent;

		for (int32 pass = 0; pass < 3; pass++) {
			float cursor = x;
			int32 i = line.start;
			while (i < line.end) {
				const pdf_char& first = text.Char(i);
				const pdf_run& run = text.Run(first.run);
				int32 font = first.glyph >= 0
					? fDocument.GlyphResource(first.glyph) : -1;

				// A segment: same run, and for text the same font.
				int32 j = i;
				float width = 0;
				while (j < line.end) {
					const pdf_char& ch = text.Char(j);
					if (ch.run != first.run)
						break;
					if (pass == 1 && ch.glyph >= 0
						&& fDocument.GlyphResource(ch.glyph) != font) {
						break;
					}
					width += ch.advance;
					j++;
				}

				if (pass == 0 && run.box) {
					float pad = run.size * 0.18f;
					_FillRect(cursor - pad, baseline - run.size * 0.95f,
						cursor + width + pad, baseline + run.size * 0.3f,
						kCodePaper);
				} else if (pass == 1 && font >= 0) {
					c.Append("BT /F");
					c.AppendInt(font);
					c.Append(' ');
					pdf_number(c, run.size);
					c.Append(" Tf ");
					_ColorInline(run.color);
					pdf_number(c, cursor);
					c.Append(' ');
					pdf_number(c, pdfBaseline);
					c.Append(" Td <");
					for (int32 k = i; k < j; k++) {
						const pdf_char& ch = text.Char(k);
						if (ch.glyph >= 0)
							fDocument.AppendGlyphCode(c, ch.glyph);
					}
					c.Append("> Tj ET\n");
				} else if (pass == 2 && run.underline) {
					float y = baseline + run.size * 0.13f;
					_StrokeLine(cursor, y, cursor + width, y,
						run.size * 0.055f, run.color);
					if (run.url.Length() > 0) {
						fDocument.AddLink(page, cursor,
							_Y(baseline + run.size * 0.3f), cursor + width,
							_Y(baseline - run.size * 0.95f),
							run.url.String(), run.url.Length());
					}
				}
				cursor += width;
				i = j;
			}
		}
	}

	void _ColorInline(const pdf_color& color)
	{
		MdBuffer& c = *fContent;
		pdf_number(c, color.red, 3);
		c.Append(' ');
		pdf_number(c, color.green, 3);
		c.Append(' ');
		pdf_number(c, color.blue, 3);
		c.Append(" rg ");
	}

	// The bars to the left of quoted lines, joined up with the previous
	// line of the same quote on the same page.
	void _DrawQuoteBars(float top, float bottom)
	{
		for (int32 i = 0; i < fNestCount && i < kMaxNest; i++) {
			if (!fNest[i].quote)
				continue;
			float from = top;
			if (fBarPage[i] == fPage && fBarBottom[i] >= 0
				&& fBarBottom[i] < top) {
				from = fBarBottom[i];
			}
			float x = fNest[i].x + 1;
			_FillRect(x, from, x + 2.5f, bottom, kBarInk);
			fBarBottom[i] = bottom;
			fBarPage[i] = fPage;
		}
	}

	// A list item's bullet, number or check box, beside its first line.
	void _DrawMarker(float top, float height, float size)
	{
		fMarkerPending = false;
		float left = _Left();
		float baseline = _Baseline(top, height, size);
		float middle = baseline - kBaseSize * 0.33f;

		if (fMarkerTask != MD_TASK_NONE) {
			float side = kBaseSize * 0.82f;
			float x = left - kBaseSize * 1.3f;
			float y = middle - side / 2;
			_Color(kMarkerInk, true);
			MdBuffer& c = *fContent;
			c.Append("0.7 w ");
			pdf_number(c, x);
			c.Append(' ');
			pdf_number(c, _Y(y + side));
			c.Append(' ');
			pdf_number(c, side);
			c.Append(' ');
			pdf_number(c, side);
			c.Append(" re S\n");
			if (fMarkerTask == MD_TASK_DONE) {
				c.Append("1.1 w ");
				pdf_number(c, x + side * 0.2f);
				c.Append(' ');
				pdf_number(c, _Y(y + side * 0.5f));
				c.Append(" m ");
				pdf_number(c, x + side * 0.42f);
				c.Append(' ');
				pdf_number(c, _Y(y + side * 0.75f));
				c.Append(" l ");
				pdf_number(c, x + side * 0.82f);
				c.Append(' ');
				pdf_number(c, _Y(y + side * 0.22f));
				c.Append(" l S\n");
			}
			return;
		}

		if (fMarkerText.Length() > 0) {
			Inline number;
			pdf_run style = _PlainRun(kBaseSize, kMarkerInk);
			number.Append(fMarkerText.String(), fMarkerText.Length(), style,
				fFonts);
			pdf_line line;
			line.start = 0;
			line.end = number.Count();
			line.width = number.Width(0, line.end);
			line.size = size;
			_DrawLine(number, line, left - kBaseSize * 0.45f - line.width,
				top, height, fPage);
			return;
		}

		float x = left - kBaseSize * 0.9f;
		float r = kBaseSize * 0.17f;
		if (fMarkerDepth <= 1)
			_Circle(x, middle, r, true, kMarkerInk);
		else if (fMarkerDepth == 2)
			_Circle(x, middle, r * 0.9f, false, kMarkerInk);
		else
			_FillRect(x - r * 0.85f, middle - r * 0.85f, x + r * 0.85f,
				middle + r * 0.85f, kMarkerInk);
	}

	// A list item whose first block is not text (a nested list, a table,
	// or nothing): its marker goes on a line of its own.
	void _FlushPendingMarker()
	{
		if (!fMarkerPending)
			return;
		if (!fText.IsEmpty()) {
			_FlushText(1.5f, 0);
			return;
		}
		float height = kBaseSize * 1.5f;
		float top = _Place(height, 0);
		_DrawQuoteBars(top, top + height);
		_DrawMarker(top, height, kBaseSize);
	}

	// Sets the collected text as a paragraph at the current indentation.
	void _FlushText(float factor, float keep)
	{
		fFirstPage = -1;
		if (fText.IsEmpty() && !fMarkerPending)
			return;
		float left = _Left();
		float right = _Right();
		int32 count = break_lines(fText, right - left, false, fLines,
			fLineCapacity, kBaseSize);
		for (int32 i = 0; i < count; i++) {
			const pdf_line& line = fLines[i];
			float height = line.size * factor;
			float top = _Place(height, i == count - 1 ? keep : 0);
			if (i == 0) {
				fFirstPage = fPage;
				fFirstTop = top;
			}
			_DrawQuoteBars(top, top + height);
			if (fMarkerPending)
				_DrawMarker(top, height, line.size);
			_DrawLine(fText, line, left, top, height, fPage);
		}
		fText.Clear();
	}

	// The heading just set becomes a bookmark, and a destination under the
	// anchor GitHub would give it ("-1", "-2" after repeats), for links.
	void _MarkHeading()
	{
		if (fFirstPage < 0)
			return;
		BString title(fHeadingText);
		title.ReplaceAll('\n', ' ');
		title.Trim();
		// A little above the heading, so it is not flush with the window.
		float top = fFirstTop - kBaseSize;
		if (top < 0)
			top = 0;
		if (title.Length() > 0)
			fDocument.AddBookmark(fHeading, title.String(), fFirstPage,
				_Y(top));

		MdBuffer anchor;
		md_heading_anchor(title.String(), title.Length(), anchor);
		if (anchor.Length() == 0)
			return;
		BString unique(anchor.String());
		for (int32 n = 1; fAnchors.HasString(unique); n++) {
			unique = anchor.String();
			unique << "-" << n;
		}
		fAnchors.Add(unique);
		fDocument.AddDestination(unique.String(), fFirstPage, _Y(top));
	}

	static int _HexDigit(char c)
	{
		if (c >= '0' && c <= '9')
			return c - '0';
		if (c >= 'a' && c <= 'f')
			return c - 'a' + 10;
		if (c >= 'A' && c <= 'F')
			return c - 'A' + 10;
		return -1;
	}

	static void _DecodePercent(const char* text, size_t length, BString& out)
	{
		out = "";
		for (size_t i = 0; i < length; i++) {
			int high, low;
			if (text[i] == '%' && i + 2 < length
				&& (high = _HexDigit(text[i + 1])) >= 0
				&& (low = _HexDigit(text[i + 2])) >= 0) {
				out << (char)(high * 16 + low);
				i += 2;
			} else
				out << text[i];
		}
	}

	// A code block: shaded, lines kept as they are and wrapped only where
	// they do not fit.
	void _FlushCode()
	{
		float left = _Left();
		float right = _Right();
		float pad = kBaseSize * 0.6f;
		float size = kBaseSize * 0.9f;
		float height = size * 1.4f;

		// The parser hands over the block's final newline too.
		int32 count = break_lines(fText, right - left - pad * 2, true,
			fLines, fLineCapacity, size);
		for (int32 i = 0; i < count; i++) {
			bool first = i == 0;
			bool last = i == count - 1;
			float extraTop = first ? pad : 0;
			float extraBottom = last ? pad : 0;
			float top = _Place(height + extraTop + extraBottom, 0);
			// A block split over pages gets padding on both sides of the
			// break as well.
			_FillRect(left, top, right, top + height + extraTop + extraBottom,
				kCodePaper);
			_DrawQuoteBars(top, top + height + extraTop + extraBottom);
			if (fMarkerPending)
				_DrawMarker(top + extraTop, height, size);
			_DrawLine(fText, fLines[i], left + pad, top + extraTop, height,
				fPage);
		}
		fText.Clear();
	}

	bool _PlaceImage(const char* path)
	{
		float left = _Left();
		float right = _Right();
		float available = right - left;

		int32 width, height, pixelWidth;
		unsigned char* rgb;
		unsigned char* alpha;
		// About 200 dpi at the widest it can be shown.
		if (!load_image(path, (int32)(available * 200 / 72), width, height,
				pixelWidth, rgb, alpha)) {
			return false;
		}

		// Shown at 96 dpi like a browser would, but no wider than the text
		// and no taller than most of a page.
		float shownWidth = pixelWidth * 0.75f;
		if (shownWidth > available)
			shownWidth = available;
		float shownHeight = shownWidth * height / width;
		float maxHeight = (kPageHeight - kMarginTop - kMarginBottom) * 0.8f;
		if (shownHeight > maxHeight) {
			shownWidth *= maxHeight / shownHeight;
			shownHeight = maxHeight;
		}

		int32 image = fDocument.AddImage(width, height, rgb, alpha);
		free(rgb);
		free(alpha);
		if (image < 0)
			return false;

		// Text before the image in the same paragraph comes first.
		if (!fText.IsEmpty())
			_FlushText(1.5f, 0);
		_Space(kBaseSize * 0.4f);
		float top = _Place(shownHeight, 0);
		_DrawQuoteBars(top, top + shownHeight);
		if (fMarkerPending)
			_DrawMarker(top, kBaseSize * 1.5f, kBaseSize);

		MdBuffer& c = *fContent;
		c.Append("q ");
		pdf_number(c, shownWidth);
		c.Append(" 0 0 ");
		pdf_number(c, shownHeight);
		c.Append(' ');
		pdf_number(c, left);
		c.Append(' ');
		pdf_number(c, _Y(top + shownHeight));
		c.Append(" cm /Im");
		c.AppendInt(image);
		c.Append(" Do Q\n");
		fSpace = kBaseSize * 0.4f;
		return true;
	}

	void _ClearTable()
	{
		for (int32 r = 0; r < fRows.CountItems(); r++) {
			BList* row = (BList*)fRows.ItemAt(r);
			for (int32 c = 0; c < row->CountItems(); c++) {
				table_cell* cell = (table_cell*)row->ItemAt(c);
				delete cell->text;
				delete cell;
			}
			delete row;
		}
		fRows.MakeEmpty();
		fRowIsHeader.MakeEmpty();
	}

	// Column widths: every column as wide as its widest line when that
	// fits; otherwise each gets at least its longest word and the rest of
	// the width is shared out by how much more each would like.
	void _FlushTable()
	{
		int32 columns = 0;
		for (int32 r = 0; r < fRows.CountItems(); r++) {
			int32 count = ((BList*)fRows.ItemAt(r))->CountItems();
			if (count > columns)
				columns = count;
		}
		if (columns == 0) {
			_ClearTable();
			return;
		}

		const float padX = kBaseSize * 0.55f;
		const float padY = kBaseSize * 0.35f;
		float left = _Left();
		float available = _Right() - left;

		float* natural = new float[columns];
		float* minimum = new float[columns];
		float* widths = new float[columns];
		for (int32 c = 0; c < columns; c++) {
			natural[c] = minimum[c] = padX * 2 + kBaseSize;
		}
		for (int32 r = 0; r < fRows.CountItems(); r++) {
			BList* row = (BList*)fRows.ItemAt(r);
			for (int32 c = 0; c < row->CountItems(); c++) {
				Inline* text = ((table_cell*)row->ItemAt(c))->text;
				float full = text->Width(0, text->Count()) + padX * 2;
				float word = text->LongestWord() + padX * 2;
				if (full > natural[c])
					natural[c] = full;
				if (word > minimum[c])
					minimum[c] = word;
			}
		}

		float totalNatural = 0;
		float totalMinimum = 0;
		for (int32 c = 0; c < columns; c++) {
			totalNatural += natural[c];
			totalMinimum += minimum[c];
		}
		if (totalNatural <= available) {
			for (int32 c = 0; c < columns; c++)
				widths[c] = natural[c];
		} else if (totalMinimum >= available) {
			for (int32 c = 0; c < columns; c++)
				widths[c] = minimum[c] * available / totalMinimum;
		} else {
			float extra = available - totalMinimum;
			float wanted = totalNatural - totalMinimum;
			for (int32 c = 0; c < columns; c++) {
				widths[c] = minimum[c]
					+ (natural[c] - minimum[c]) * extra / wanted;
			}
		}

		int32 headerRow = -1;
		if (fRows.CountItems() > 0 && fRowIsHeader.ItemAt(0) != NULL)
			headerRow = 0;

		int32 rowPage = -1;
		for (int32 r = 0; r < fRows.CountItems(); r++) {
			float height = _RowHeight(r, widths, padX, padY);
			int32 before = fPage;
			float top = _Place(height, 0);
			bool newPage = fPage != before || rowPage < 0;
			// The header row again at the top of each further page.
			if (newPage && rowPage >= 0 && headerRow >= 0 && r != headerRow) {
				float headerHeight = _RowHeight(headerRow, widths, padX,
					padY);
				_DrawRow(headerRow, top, headerHeight, left, widths, columns,
					padX, padY, true);
				top += headerHeight;
				fY = top + height;
			}
			_DrawRow(r, top, height, left, widths, columns, padX, padY,
				newPage);
			rowPage = fPage;
		}

		delete[] natural;
		delete[] minimum;
		delete[] widths;
		_ClearTable();
	}

	float _RowHeight(int32 r, const float* widths, float padX, float padY)
	{
		BList* row = (BList*)fRows.ItemAt(r);
		float height = kBaseSize * 1.35f;
		for (int32 c = 0; c < row->CountItems(); c++) {
			Inline* text = ((table_cell*)row->ItemAt(c))->text;
			int32 count = break_lines(*text, widths[c] - padX * 2, false,
				fLines, fLineCapacity, kBaseSize);
			float cellHeight = 0;
			for (int32 i = 0; i < count; i++)
				cellHeight += fLines[i].size * 1.35f;
			if (cellHeight > height)
				height = cellHeight;
		}
		return height + padY * 2;
	}

	void _DrawRow(int32 r, float top, float height, float left,
		const float* widths, int32 columns, float padX, float padY,
		bool topLine)
	{
		BList* row = (BList*)fRows.ItemAt(r);
		bool header = fRowIsHeader.ItemAt(r) != NULL;
		float right = left;
		for (int32 c = 0; c < columns; c++)
			right += widths[c];

		if (header)
			_FillRect(left, top, right, top + height, kHeaderPaper);

		float x = left;
		for (int32 c = 0; c < columns; c++) {
			if (c < row->CountItems()) {
				table_cell* cell = (table_cell*)row->ItemAt(c);
				int32 count = break_lines(*cell->text, widths[c] - padX * 2,
					false, fLines, fLineCapacity, kBaseSize);
				float y = top + padY;
				for (int32 i = 0; i < count; i++) {
					const pdf_line& line = fLines[i];
					float lineHeight = line.size * 1.35f;
					float inner = widths[c] - padX * 2;
					float offset = 0;
					if (cell->align == MD_ALIGN_RIGHT)
						offset = inner - line.width;
					else if (cell->align == MD_ALIGN_CENTER)
						offset = (inner - line.width) / 2;
					if (offset < 0)
						offset = 0;
					_DrawLine(*cell->text, line, x + padX + offset, y,
						lineHeight, fPage);
					y += lineHeight;
				}
			}
			x += widths[c];
		}

		const float line = 0.6f;
		if (topLine)
			_StrokeLine(left, top, right, top, line, kRuleInk);
		_StrokeLine(left, top + height, right, top + height,
			header ? line * 1.6f : line, kRuleInk);
		x = left;
		for (int32 c = 0; c <= columns; c++) {
			_StrokeLine(x, top, x, top + height, line, kRuleInk);
			if (c < columns)
				x += widths[c];
		}
	}

	PdfDocument&		fDocument;
	PdfFonts&			fFonts;
	pdf_export_options	fOptions;

	int32				fPage;
	MdBuffer*			fContent;
	float				fY;
	float				fSpace;

	Inline				fText;
	pdf_line*			fLines;
	int32				fLineCapacity;

	nest				fNest[kMaxNest];
	int32				fNestCount;
	float				fBarBottom[kMaxNest];
	int32				fBarPage[kMaxNest];

	list_state			fLists[kMaxNest];
	int32				fListDepth;
	bool				fMarkerPending;
	int32				fMarkerDepth;
	int32				fMarkerTask;
	BString				fMarkerText;

	int32				fHeading;
	bool				fCodeBlock;
	int32				fBold;
	int32				fItalic;
	int32				fCode;
	int32				fLink;
	BString				fUrl;
	bool				fTight;
	BString				fHeadingText;
	BStringList			fAnchors;
	int32				fFirstPage;	// where _FlushText put its first line
	float				fFirstTop;

	bool				fInTable;
	bool				fTableHeader;
	BList				fRows;
	BList				fRowIsHeader;
	Inline*				fTarget;
};


// #pragma mark - export


status_t
pdf_export(const char* text, size_t length, const char* path,
	const pdf_export_options& options)
{
	// Should a font file turn out not to be one that can be cut down, the
	// document is set again with that font's glyphs as outlines; should
	// that fail too, with every glyph as one.
	MdBuffer data;
	BStringList refused;
	for (int attempt = 0; attempt < 3; attempt++) {
		PdfDocument document;
		document.SetPageSize(kPageWidth, kPageHeight);
		document.SetTitle(options.title);
		document.SetLanguage(options.language);

		PdfFonts fonts(document, attempt < 2, refused);
		{
			PdfLayout layout(document, fonts, options);
			md_parse(text, length, layout);
			layout.Finish();
		}
		if (!fonts.Finish() && attempt < 2)
			continue;

		document.Write(data);
		break;
	}

	BFile file(path, B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	status_t status = file.InitCheck();
	if (status != B_OK)
		return status;
	ssize_t written = file.Write(data.String(), data.Length());
	if (written < 0)
		return (status_t)written;
	if ((size_t)written != data.Length())
		return B_IO_ERROR;

	BNodeInfo info(&file);
	info.SetType("application/pdf");
	return B_OK;
}
