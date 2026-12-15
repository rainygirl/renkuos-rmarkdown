/*
 * PdfWriter -- the file-format half of R Markdown's PDF export, kept free of
 * the Haiku kits like MarkdownHtml so the tests can run it on any host.
 *
 * Text is drawn with Type 3 fonts whose glyphs are the outlines of the
 * system's own fonts, passed in as PDF path operators. That makes the PDF
 * self-contained whatever format the font is in (TrueType, CFF, a TrueType
 * collection such as Noto Sans CJK) and embeds only the glyphs the document
 * uses. Every font carries a ToUnicode map, so the text stays searchable and
 * can be copied out.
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


class PdfDocument {
public:
							PdfDocument();
							~PdfDocument();

	// Page size in points; every page has the same.
			void			SetPageSize(double width, double height);
			void			SetTitle(const char* utf8);
			void			SetLanguage(const char* language);

	// Glyphs. A glyph is drawn by its index; the document groups them into
	// Type 3 fonts of 256 each. advance is in 1/1000 em, the outline is PDF
	// path operators ("m l c h") in the same units, y up; empty for a blank.
			int				AddGlyph(unsigned int unicode, double advance);
			void			SetGlyphOutline(int glyph, const char* path,
								double minX, double minY, double maxX,
								double maxY);
			int				CountGlyphs() const { return fGlyphCount; }
			double			GlyphAdvance(int glyph) const;
	// Which font resource (/T<n>) and which code a glyph is drawn with.
	static	int				GlyphFont(int glyph) { return glyph >> 8; }
	static	int				GlyphCode(int glyph) { return glyph & 0xff; }

	// Images: 8-bit RGB samples, and optionally an 8-bit alpha channel of
	// the same size. Returns the image's index, drawn as /Im<n> Do.
			int				AddImage(int width, int height,
								const unsigned char* rgb,
								const unsigned char* alpha);

	// Pages: content is the page's content stream, drawn in points from the
	// bottom-left corner. Links are clickable rectangles.
			int				AddPage();
			MdBuffer&		PageContent(int page);
			void			AddLink(int page, double left, double bottom,
								double right, double top, const char* url,
								size_t urlLength);
			int				CountPages() const { return fPageCount; }

	// The whole file.
			void			Write(MdBuffer& out);

private:
							PdfDocument(const PdfDocument&);
			PdfDocument&	operator=(const PdfDocument&);

	struct glyph;
	struct image;
	struct page;
	struct link;

			int				_Reserve();
			void			_Begin(MdBuffer& out, int object);
			void			_Stream(MdBuffer& out, int object,
								const char* dictionary, const void* data,
								size_t length, bool compress);

			double			fWidth;
			double			fHeight;
			MdBuffer		fTitle;
			MdBuffer		fLanguage;

			glyph*			fGlyphs;
			int				fGlyphCount;
			int				fGlyphCapacity;

			image*			fImages;
			int				fImageCount;
			int				fImageCapacity;

			page*			fPages;
			int				fPageCount;
			int				fPageCapacity;

			long*			fOffsets;
			int				fObjectCount;
			int				fObjectCapacity;
};

#endif	// PDF_WRITER_H
