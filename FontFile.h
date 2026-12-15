/*
 * FontFile -- reads TrueType and OpenType font files (.ttf, .otf, .ttc) and
 * cuts TrueType ones down to the glyphs a document uses, for the PDF export.
 * Kept free of the Haiku kits like PdfWriter, so the tests run it anywhere.
 *
 * Only what the export needs: a face's names and style, its character map
 * and advances, and a subset of a 'glyf' font whose glyph i is the i-th
 * glyph asked for, which is what a PDF CIDFontType2 with an identity
 * CIDToGIDMap wants. CFF and CFF2 outlines are recognized but not cut
 * down; the export draws those glyphs another way.
 *
 * The file is read a table at a time, never whole: a CJK font can be tens
 * of megabytes, and only its directory, a few small tables and the glyphs
 * used are ever needed.
 *
 * Plain C++98: it also builds with the gcc 2.95 of a 32-bit Haiku.
 *
 * Distributed under the terms of the MIT License.
 */
#ifndef FONT_FILE_H
#define FONT_FILE_H

#include <stdio.h>

#include "MarkdownHtml.h"


class FontFile {
public:
							FontFile();
							~FontFile();

	// A file on disk, or a copy of one in memory (for the tests).
			bool			Open(const char* path);
			bool			OpenMemory(const void* data, size_t length);
			void			Close();

	// A collection (.ttc) has several faces; any other file has one.
			int				CountFaces() const { return fFaceCount; }
			bool			SelectFace(int index);

	// A name from the 'name' table in UTF-8: 1 family, 2 style, 6 the
	// PostScript name, 16/17 the typographic family and style.
			bool			GetName(int id, MdBuffer& out);

	// What the face is.
			bool			HasTable(const char* tag) const;
			bool			HasTrueTypeOutlines() const;
			bool			IsVariable() const;
			bool			IsBold() const;
			bool			IsItalic() const;
			bool			IsFixedPitch() const;

	// Metrics, in font units.
			int				UnitsPerEm() const { return fUnitsPerEm; }
			int				CountGlyphs() const { return fGlyphCount; }
			int				Ascender() const { return fAscender; }
			int				Descender() const { return fDescender; }
			int				CapHeight() const { return fCapHeight; }
			int				Weight() const { return fWeight; }
			double			ItalicAngle() const { return fItalicAngle; }
			const int*		BoundingBox() const { return fBounds; }

	// The glyph for a character (0 when the face has none), and a glyph's
	// advance.
			int				GlyphFor(unsigned int unicode);
			int				Advance(int glyph);

	// A TrueType font with glyphs[i] as its glyph i, glyphs[0] normally 0
	// (.notdef). Composite glyphs bring the glyphs they are built from
	// along, numbered after the ones asked for. Keeps the hinting programs.
			bool			Subset(const int* glyphs, int count,
								MdBuffer& out);

private:
							FontFile(const FontFile&);
			FontFile&		operator=(const FontFile&);

	struct table {
		unsigned long	tag;
		unsigned long	offset;
		unsigned long	length;
	};

			bool			_Read(unsigned long offset, void* buffer,
								size_t length);
			bool			_ReadTable(const char* tag, MdBuffer& out);
			const table*	_Find(const char* tag) const;
			bool			_LoadCharacterMap();
			bool			_LoadMetrics();
			bool			_GlyphRange(int glyph, unsigned long& offset,
								unsigned long& length);

			FILE*			fFile;
			const unsigned char* fMemory;
			size_t			fMemoryLength;
			size_t			fFileLength;

			int				fFaceCount;
			unsigned long*	fFaceOffsets;

			table*			fTables;
			int				fTableCount;

			int				fUnitsPerEm;
			int				fGlyphCount;
			int				fLocaFormat;
			int				fAscender;
			int				fDescender;
			int				fCapHeight;
			int				fWeight;
			int				fMacStyle;
			int				fSelection;
			double			fItalicAngle;
			bool			fFixedPitch;
			int				fBounds[4];

			MdBuffer		fCharacterMap;	// the chosen cmap subtable
			int				fCharacterMapFormat;
			bool			fCharacterMapLoaded;
			MdBuffer		fMetrics;		// hmtx
			int				fMetricCount;	// hhea numberOfHMetrics
			bool			fMetricsLoaded;
			MdBuffer		fLocations;		// loca
			bool			fLocationsLoaded;
};

#endif	// FONT_FILE_H
