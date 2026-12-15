/*
 * FontFile -- reads TrueType and OpenType font files (.ttf, .otf, .ttc) and
 * cuts them down to the glyphs a document uses, for the PDF export. Kept
 * free of the Haiku kits like PdfWriter, so the tests run it anywhere.
 *
 * Only what the export needs: a face's names and style, its character map
 * and advances, and a subset whose glyph i is the i-th glyph asked for:
 *
 *  - from a 'glyf' font, a TrueType font, for a PDF CIDFontType2 with an
 *    identity CIDToGIDMap;
 *  - from a 'CFF ' font, a bare CID-keyed CFF font whose CID i is glyph
 *    i, for a PDF CIDFontType0 (FontFile3 /CIDFontType0C), its
 *    subroutines written out in place;
 *  - from a variable 'CFF2' font (Noto Sans CJK VF), the glyphs at one of
 *    its named instances (SetInstance) or at its default, as a TrueType
 *    font like the first kind. (FontFileCff.cpp)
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
	// 'CFF ' or 'CFF2' outlines.
			bool			HasCffOutlines() const;

	// A variable font's named instances ('fvar'), by their style names
	// ("Regular", "Bold"). SetInstance(-1) goes back to the default; the
	// weight then is the instance's.
			int				CountInstances();
			bool			GetInstanceName(int index, MdBuffer& out);
			bool			SetInstance(int index);
			int				Instance() const { return fInstance; }
	// Name 6, or for an instance its own PostScript name.
			bool			GetPostScriptName(MdBuffer& out);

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

	// Whether Subset() can be expected to work: a static TrueType font, or
	// a CFF or CFF2 one in 1/1000 em; and whether it makes a CFF font
	// (from CFF) rather than a TrueType one.
			bool			CanSubset();
			bool			SubsetIsCff() const;

	// A font with glyphs[i] as its glyph i, glyphs[0] normally 0
	// (.notdef). TrueType: composite glyphs bring the glyphs they are built
	// from along, numbered after the ones asked for; the hinting programs
	// are kept. CFF: a CID-keyed CFF with CID i = glyph i. CFF2: TrueType
	// at the instance, with the source's advances.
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
			bool			_SubsetTrueType(const int* glyphs, int count,
								MdBuffer& out);
			bool			_WriteTrueType(MdBuffer& head, MdBuffer& hhea,
								MdBuffer& maxp, MdBuffer& hmtx,
								MdBuffer& loca, MdBuffer& glyf,
								MdBuffer& out);
			void			_ResetAxes();
			bool			_LoadAxes();
			double			_Normalize(int axis, double value);
			bool			_SubsetCff(const int* glyphs, int count,
								MdBuffer& out, bool checkOnly);

	friend struct cff_reader;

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

	enum { kMaxAxes = 16 };
	struct axis {
		unsigned long	tag;
		double			minimum;
		double			normal;		// the default
		double			maximum;
	};
			axis			fAxes[kMaxAxes];
			int				fAxisCount;		// -1 before 'fvar' is read
			int				fInstanceCount;
			int				fInstance;
			double			fCoordinates[kMaxAxes];	// normalized, avar'd
			int				fDefaultWeight;
};

#endif	// FONT_FILE_H
