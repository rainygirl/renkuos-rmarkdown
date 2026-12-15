/*
 * PdfWriter -- the file-format half of R Markdown's PDF export, kept free of
 * the Haiku kits like MarkdownHtml so the tests can run it on any host.
 *
 * Text is drawn in two kinds of font:
 *
 *  - Font files embedded as themselves: a Type 0 font over a CIDFontType2
 *    (TrueType) or a CIDFontType0 (CFF, FontFile3 /CIDFontType0C) whose
 *    program is a subset of the system's font file holding only the glyphs
 *    the document uses (FontFile.cpp cuts it down; a variable CFF2 font
 *    such as Noto Sans CJK comes out as TrueType at the instance
 *    app_server draws). Character codes are two bytes and are the subset's
 *    glyph numbers (Identity-H, with an identity CIDToGIDMap for
 *    TrueType). This is real text, drawn by the reader's own font engine.
 *  - Type 3 fonts, for glyphs whose font cannot be embedded that way
 *    (app_server's synthetic bold and italic, variable TrueType fonts, or
 *    a font file that turns out not to be one FontFile can cut down).
 *    Their glyphs are the system's outlines passed in as PDF path
 *    operators, 256 to a font.
 *
 * Every font carries a ToUnicode map, so text of either kind can be
 * searched and copied out, Korean and Japanese included.
 *
 * The document also gets bookmarks (an outline) and links: to web
 * addresses, and to named places in the document itself.
 *
 * Streams are compressed with a small built-in deflate encoder (fixed
 * Huffman codes), so nothing beyond the C runtime is needed.
 *
 * Plain C++98: it also builds with the gcc 2.95 of a 32-bit Haiku.
 *
 * Distributed under the terms of the MIT License.
 */
#ifndef PDF_WRITER_H
#define PDF_WRITER_H

#include "MarkdownHtml.h"


// zlib-format (RFC 1950) deflate of data, appended to out.
void pdf_deflate(const void* data, size_t length, MdBuffer& out);

// A number as PDF writes it: no exponent, at most `decimals` places, no
// trailing zeros, '.' whatever the locale.
void pdf_number(MdBuffer& out, double value, int decimals = 2);


// What an embedded font's descriptor says about it; lengths in 1/1000 em.
struct pdf_font_info {
	const char*		name;			// PostScript name, without subset tag
	double			ascent;
	double			descent;		// negative, below the baseline
	double			capHeight;
	double			bounds[4];
	double			italicAngle;
	int				weight;			// 100-900
	bool			fixedPitch;
	bool			italic;
};


class PdfDocument {
public:
							PdfDocument();
							~PdfDocument();

	// Page size in points; every page has the same.
			void			SetPageSize(double width, double height);
			void			SetTitle(const char* utf8);
			void			SetLanguage(const char* language);

	// Glyphs. A glyph is drawn by its index. advance is in 1/1000 em.
	//
	// Type 3 glyphs: the document groups them into fonts of 256 each. The
	// outline is PDF path operators ("m l c h") in 1/1000 em, y up; empty
	// for a blank.
			int				AddGlyph(unsigned int unicode, double advance);
			void			SetGlyphOutline(int glyph, const char* path,
								double minX, double minY, double maxX,
								double maxY);
	// Embedded fonts: AddFont() returns the font's number. Its glyphs are
	// numbered 1, 2, ... in the order they are added (the CIDs); the
	// program set at the end must have glyph i for CID i, and glyph 0 for
	// .notdef: a TrueType font, or with cff a bare CID-keyed CFF font. A
	// font left without a program is written without one.
			int				AddFont(const pdf_font_info& info);
			int				AddFontGlyph(int font, unsigned int unicode,
								double advance);
			int				CountFontGlyphs(int font) const;
			void			SetFontProgram(int font, const void* data,
								size_t length, bool cff = false);

			int				CountGlyphs() const { return fGlyphCount; }
			double			GlyphAdvance(int glyph) const;
	// The font resource a glyph is drawn with (/F<n>), and its code in
	// that font as hex digits (two for Type 3, four for embedded fonts).
			int				GlyphResource(int glyph) const;
			void			AppendGlyphCode(MdBuffer& out, int glyph) const;

	// Images: 8-bit RGB samples, and optionally an 8-bit alpha channel of
	// the same size. Returns the image's index, drawn as /Im<n> Do.
			int				AddImage(int width, int height,
								const unsigned char* rgb,
								const unsigned char* alpha);

	// Pages: content is the page's content stream, drawn in points from the
	// bottom-left corner.
			int				AddPage();
			MdBuffer&		PageContent(int page);
			int				CountPages() const { return fPageCount; }

	// Links are clickable rectangles. A url of "#name" goes to the
	// destination of that name (see AddDestination); one that names none is
	// left out. Anything else opens the address.
			void			AddLink(int page, double left, double bottom,
								double right, double top, const char* url,
								size_t urlLength);
	// A place in the document: the top of something on a page, y in points
	// from the bottom.
			void			AddDestination(const char* name, int page,
								double top);
	// A bookmark; levels nest like headings (1 the outermost).
			void			AddBookmark(int level, const char* utf8Title,
								int page, double top);

	// The whole file.
			void			Write(MdBuffer& out);

private:
							PdfDocument(const PdfDocument&);
			PdfDocument&	operator=(const PdfDocument&);

	struct glyph;
	struct resource;
	struct image;
	struct page;
	struct link;
	struct place;

			int				_AddResource(bool type3);
			int				_AddGlyph(int resource, unsigned int unicode,
								double advance);
			const place*	_FindDestination(const char* name) const;
			int				_Reserve();
			void			_Begin(MdBuffer& out, int object);
			void			_Stream(MdBuffer& out, int object,
								const char* dictionary, const void* data,
								size_t length, bool compress);
			void			_WriteType3(MdBuffer& out, int resource,
								int fontObject, int firstObject);
			void			_WriteTrueType(MdBuffer& out, int resource,
								int fontObject);
			void			_WriteOutline(MdBuffer& out, int root,
								int first, const int* pageObjects);

			double			fWidth;
			double			fHeight;
			MdBuffer		fTitle;
			MdBuffer		fLanguage;

			glyph*			fGlyphs;
			int				fGlyphCount;
			int				fGlyphCapacity;

			resource*		fResources;
			int				fResourceCount;
			int				fResourceCapacity;
			int				fType3Resource;	// the one being filled, or -1

			image*			fImages;
			int				fImageCount;
			int				fImageCapacity;

			page*			fPages;
			int				fPageCount;
			int				fPageCapacity;

			place*			fDestinations;
			int				fDestinationCount;
			int				fDestinationCapacity;
			place*			fBookmarks;
			int				fBookmarkCount;
			int				fBookmarkCapacity;

			long*			fOffsets;
			int				fObjectCount;
			int				fObjectCapacity;
};

#endif	// PDF_WRITER_H
