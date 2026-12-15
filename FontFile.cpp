/*
 * FontFile -- see FontFile.h.
 *
 * Distributed under the terms of the MIT License.
 */

#include "FontFile.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>


static unsigned int
u16(const unsigned char* p)
{
	return (p[0] << 8) | p[1];
}


static int
s16(const unsigned char* p)
{
	int value = (p[0] << 8) | p[1];
	return value >= 0x8000 ? value - 0x10000 : value;
}


static unsigned long
u32(const unsigned char* p)
{
	return ((unsigned long)p[0] << 24) | ((unsigned long)p[1] << 16)
		| ((unsigned long)p[2] << 8) | p[3];
}


static unsigned long
make_tag(const char* tag)
{
	return u32((const unsigned char*)tag);
}


static void
put16(MdBuffer& out, unsigned int value)
{
	out.Append((char)((value >> 8) & 0xff));
	out.Append((char)(value & 0xff));
}


static void
put32(MdBuffer& out, unsigned long value)
{
	out.Append((char)((value >> 24) & 0xff));
	out.Append((char)((value >> 16) & 0xff));
	out.Append((char)((value >> 8) & 0xff));
	out.Append((char)(value & 0xff));
}


// MdBuffer only hands out a const pointer; the tables built here are
// patched in place after they are put together.
static unsigned char*
bytes_of(MdBuffer& buffer)
{
	return (unsigned char*)buffer.String();
}


static void
set16(MdBuffer& buffer, size_t offset, unsigned int value)
{
	if (offset + 2 > buffer.Length())
		return;
	unsigned char* p = bytes_of(buffer) + offset;
	p[0] = (value >> 8) & 0xff;
	p[1] = value & 0xff;
}


static void
set32(MdBuffer& buffer, size_t offset, unsigned long value)
{
	if (offset + 4 > buffer.Length())
		return;
	unsigned char* p = bytes_of(buffer) + offset;
	p[0] = (value >> 24) & 0xff;
	p[1] = (value >> 16) & 0xff;
	p[2] = (value >> 8) & 0xff;
	p[3] = value & 0xff;
}


static void
append_utf8(MdBuffer& out, unsigned long c)
{
	if (c < 0x80)
		out.Append((char)c);
	else if (c < 0x800) {
		out.Append((char)(0xc0 | (c >> 6)));
		out.Append((char)(0x80 | (c & 0x3f)));
	} else if (c < 0x10000) {
		out.Append((char)(0xe0 | (c >> 12)));
		out.Append((char)(0x80 | ((c >> 6) & 0x3f)));
		out.Append((char)(0x80 | (c & 0x3f)));
	} else {
		out.Append((char)(0xf0 | (c >> 18)));
		out.Append((char)(0x80 | ((c >> 12) & 0x3f)));
		out.Append((char)(0x80 | ((c >> 6) & 0x3f)));
		out.Append((char)(0x80 | (c & 0x3f)));
	}
}


// The checksum of a table: its big-endian 32-bit words summed, the last
// one padded with zeros.
static unsigned long
table_checksum(const unsigned char* data, size_t length)
{
	unsigned long sum = 0;
	size_t i = 0;
	for (; i + 4 <= length; i += 4)
		sum = (sum + u32(data + i)) & 0xffffffffUL;
	if (i < length) {
		unsigned char last[4] = { 0, 0, 0, 0 };
		memcpy(last, data + i, length - i);
		sum = (sum + u32(last)) & 0xffffffffUL;
	}
	return sum;
}


// #pragma mark - FontFile


FontFile::FontFile()
	:
	fFile(NULL),
	fMemory(NULL),
	fMemoryLength(0),
	fFileLength(0),
	fFaceCount(0),
	fFaceOffsets(NULL),
	fTables(NULL),
	fTableCount(0)
{
	Close();
}


FontFile::~FontFile()
{
	Close();
}


void
FontFile::Close()
{
	if (fFile != NULL)
		fclose(fFile);
	fFile = NULL;
	fMemory = NULL;
	fMemoryLength = 0;
	fFileLength = 0;
	free(fFaceOffsets);
	fFaceOffsets = NULL;
	fFaceCount = 0;
	free(fTables);
	fTables = NULL;
	fTableCount = 0;

	fUnitsPerEm = 1000;
	fGlyphCount = 0;
	fLocaFormat = -1;
	fAscender = fDescender = fCapHeight = 0;
	fWeight = 400;
	fMacStyle = 0;
	fSelection = 0;
	fItalicAngle = 0;
	fFixedPitch = false;
	fBounds[0] = fBounds[1] = fBounds[2] = fBounds[3] = 0;
	fCharacterMap.Clear();
	fCharacterMapFormat = 0;
	fCharacterMapLoaded = false;
	fMetrics.Clear();
	fMetricCount = 0;
	fMetricsLoaded = false;
	fLocations.Clear();
	fLocationsLoaded = false;
	_ResetAxes();
}


bool
FontFile::Open(const char* path)
{
	Close();
	fFile = fopen(path, "rb");
	if (fFile == NULL)
		return false;
	if (fseek(fFile, 0, SEEK_END) != 0) {
		Close();
		return false;
	}
	long length = ftell(fFile);
	if (length < 12) {
		Close();
		return false;
	}
	fFileLength = length;
	return OpenMemory(NULL, 0);
}


// With data NULL, carries on with the file Open() opened.
bool
FontFile::OpenMemory(const void* data, size_t length)
{
	if (data != NULL) {
		Close();
		fMemory = (const unsigned char*)data;
		fMemoryLength = length;
		fFileLength = length;
	}

	unsigned char header[12];
	if (!_Read(0, header, sizeof(header))) {
		Close();
		return false;
	}
	unsigned long version = u32(header);
	if (version == make_tag("ttcf")) {
		unsigned long count = u32(header + 8);
		if (count == 0 || count > 1024 || 12 + count * 4 > fFileLength) {
			Close();
			return false;
		}
		fFaceOffsets = (unsigned long*)malloc(count * sizeof(unsigned long));
		unsigned char* offsets = (unsigned char*)malloc(count * 4);
		if (fFaceOffsets == NULL || offsets == NULL
			|| !_Read(12, offsets, count * 4)) {
			free(offsets);
			Close();
			return false;
		}
		for (unsigned long i = 0; i < count; i++)
			fFaceOffsets[i] = u32(offsets + i * 4);
		free(offsets);
		fFaceCount = count;
	} else if (version == 0x00010000UL || version == make_tag("true")
		|| version == make_tag("OTTO")) {
		fFaceOffsets = (unsigned long*)malloc(sizeof(unsigned long));
		if (fFaceOffsets == NULL) {
			Close();
			return false;
		}
		fFaceOffsets[0] = 0;
		fFaceCount = 1;
	} else {
		Close();
		return false;
	}
	return SelectFace(0);
}


bool
FontFile::_Read(unsigned long offset, void* buffer, size_t length)
{
	if (offset > fFileLength || length > fFileLength - offset)
		return false;
	if (fMemory != NULL) {
		memcpy(buffer, fMemory + offset, length);
		return true;
	}
	if (fFile == NULL || fseek(fFile, offset, SEEK_SET) != 0)
		return false;
	return fread(buffer, 1, length, fFile) == length;
}


const FontFile::table*
FontFile::_Find(const char* tag) const
{
	unsigned long value = make_tag(tag);
	for (int i = 0; i < fTableCount; i++) {
		if (fTables[i].tag == value)
			return &fTables[i];
	}
	return NULL;
}


bool
FontFile::HasTable(const char* tag) const
{
	return _Find(tag) != NULL;
}


bool
FontFile::_ReadTable(const char* tag, MdBuffer& out)
{
	out.Clear();
	const table* item = _Find(tag);
	if (item == NULL)
		return false;
	if (item->length == 0)
		return true;
	char* data = (char*)malloc(item->length);
	if (data == NULL)
		return false;
	bool ok = _Read(item->offset, data, item->length);
	if (ok)
		out.Append(data, item->length);
	free(data);
	return ok;
}


bool
FontFile::SelectFace(int index)
{
	if (index < 0 || index >= fFaceCount)
		return false;

	free(fTables);
	fTables = NULL;
	fTableCount = 0;
	fCharacterMap.Clear();
	fCharacterMapLoaded = false;
	fMetrics.Clear();
	fMetricsLoaded = false;
	fLocations.Clear();
	fLocationsLoaded = false;
	_ResetAxes();

	unsigned long base = fFaceOffsets[index];
	unsigned char header[12];
	if (!_Read(base, header, sizeof(header)))
		return false;
	int count = u16(header + 4);
	if (count == 0 || count > 512)
		return false;
	unsigned char* records = (unsigned char*)malloc(count * 16);
	fTables = (table*)malloc(count * sizeof(table));
	if (records == NULL || fTables == NULL
		|| !_Read(base + 12, records, count * 16)) {
		free(records);
		return false;
	}
	for (int i = 0; i < count; i++) {
		const unsigned char* r = records + i * 16;
		table& item = fTables[fTableCount];
		item.tag = u32(r);
		item.offset = u32(r + 8);
		item.length = u32(r + 12);
		if (item.offset > fFileLength
			|| item.length > fFileLength - item.offset) {
			continue;
		}
		fTableCount++;
	}
	free(records);

	MdBuffer data;
	if (!_ReadTable("head", data) || data.Length() < 54)
		return false;
	const unsigned char* p = (const unsigned char*)data.String();
	fUnitsPerEm = u16(p + 18);
	if (fUnitsPerEm < 16 || fUnitsPerEm > 16384)
		return false;
	fBounds[0] = s16(p + 36);
	fBounds[1] = s16(p + 38);
	fBounds[2] = s16(p + 40);
	fBounds[3] = s16(p + 42);
	fMacStyle = u16(p + 44);
	fLocaFormat = s16(p + 50);

	fGlyphCount = 0;
	if (_ReadTable("maxp", data) && data.Length() >= 6)
		fGlyphCount = u16((const unsigned char*)data.String() + 4);

	fAscender = fBounds[3];
	fDescender = fBounds[1];
	if (_ReadTable("hhea", data) && data.Length() >= 36) {
		p = (const unsigned char*)data.String();
		fAscender = s16(p + 4);
		fDescender = s16(p + 6);
		fMetricCount = u16(p + 34);
	}

	fCapHeight = fAscender;
	fWeight = (fMacStyle & 1) != 0 ? 700 : 400;
	fSelection = 0;
	if (_ReadTable("OS/2", data) && data.Length() >= 64) {
		p = (const unsigned char*)data.String();
		fWeight = u16(p + 4);
		fSelection = u16(p + 62);
		if (u16(p) >= 2 && data.Length() >= 90 && s16(p + 88) > 0)
			fCapHeight = s16(p + 88);
	}

	fItalicAngle = 0;
	fFixedPitch = false;
	if (_ReadTable("post", data) && data.Length() >= 16) {
		p = (const unsigned char*)data.String();
		// A signed 16.16 fixed-point number.
		unsigned long angle = u32(p + 4);
		fItalicAngle = angle >= 0x80000000UL
			? -((double)(0xffffffffUL - angle) + 1) / 65536.0
			: angle / 65536.0;
		fFixedPitch = u32(p + 12) != 0;
	}
	fDefaultWeight = fWeight;
	return true;
}


bool
FontFile::GetName(int id, MdBuffer& out)
{
	out.Clear();
	MdBuffer data;
	if (!_ReadTable("name", data) || data.Length() < 6)
		return false;
	const unsigned char* p = (const unsigned char*)data.String();
	size_t length = data.Length();
	unsigned int count = u16(p + 2);
	unsigned int strings = u16(p + 4);

	// Windows English first, then any Windows or Unicode one, then Mac.
	int best = -1;
	int bestScore = 0;
	for (unsigned int i = 0; i < count; i++) {
		size_t r = 6 + i * 12;
		if (r + 12 > length)
			break;
		if ((int)u16(p + r + 6) != id)
			continue;
		unsigned int platform = u16(p + r);
		unsigned int encoding = u16(p + r + 2);
		unsigned int language = u16(p + r + 4);
		int score = 0;
		if (platform == 3 && (encoding == 1 || encoding == 10))
			score = language == 0x409 ? 4 : 3;
		else if (platform == 0)
			score = 2;
		else if (platform == 1 && encoding == 0)
			score = 1;
		if (score > bestScore) {
			bestScore = score;
			best = i;
		}
	}
	if (best < 0)
		return false;

	size_t r = 6 + best * 12;
	unsigned int platform = u16(p + r);
	size_t nameLength = u16(p + r + 8);
	size_t offset = strings + u16(p + r + 10);
	if (offset > length || nameLength > length - offset)
		return false;
	const unsigned char* s = p + offset;
	if (platform == 1) {
		// Mac Roman; only its ASCII half is taken as it is.
		for (size_t i = 0; i < nameLength; i++)
			append_utf8(out, s[i] < 0x80 ? s[i] : 0xfffd);
		return true;
	}
	for (size_t i = 0; i + 1 < nameLength; i += 2) {
		unsigned long c = u16(s + i);
		if (c >= 0xd800 && c < 0xdc00 && i + 3 < nameLength) {
			unsigned long low = u16(s + i + 2);
			if (low >= 0xdc00 && low < 0xe000) {
				c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00);
				i += 2;
			}
		}
		append_utf8(out, c);
	}
	return true;
}


bool
FontFile::HasTrueTypeOutlines() const
{
	return HasTable("glyf") && HasTable("loca") && HasTable("hmtx")
		&& HasTable("hhea") && HasTable("maxp")
		&& (fLocaFormat == 0 || fLocaFormat == 1) && fGlyphCount > 0;
}


bool
FontFile::HasCffOutlines() const
{
	return HasTable("CFF ") || HasTable("CFF2");
}


bool
FontFile::IsVariable() const
{
	return HasTable("fvar") || HasTable("gvar") || HasTable("CFF2");
}


bool
FontFile::IsBold() const
{
	return (fMacStyle & 1) != 0 || (fSelection & 0x20) != 0
		|| fWeight >= 600;
}


bool
FontFile::IsItalic() const
{
	return (fMacStyle & 2) != 0 || (fSelection & 0x201) != 0
		|| fItalicAngle != 0;
}


bool
FontFile::IsFixedPitch() const
{
	return fFixedPitch;
}


// #pragma mark - characters and metrics


bool
FontFile::_LoadCharacterMap()
{
	if (fCharacterMapLoaded)
		return fCharacterMapFormat != 0;
	fCharacterMapLoaded = true;

	const table* cmap = _Find("cmap");
	if (cmap == NULL || cmap->length < 4)
		return false;
	unsigned char header[4];
	if (!_Read(cmap->offset, header, 4))
		return false;
	unsigned int count = u16(header + 2);
	if (4 + count * 8 > cmap->length)
		return false;
	unsigned char* records = (unsigned char*)malloc(count * 8 + 1);
	if (records == NULL || !_Read(cmap->offset + 4, records, count * 8)) {
		free(records);
		return false;
	}

	// The full Unicode map (format 12) when there is one, else the BMP
	// one (format 4).
	unsigned long best = 0;
	int bestScore = 0;
	for (unsigned int i = 0; i < count; i++) {
		const unsigned char* r = records + i * 8;
		unsigned int platform = u16(r);
		unsigned int encoding = u16(r + 2);
		unsigned long offset = u32(r + 4);
		unsigned char format[2];
		if (offset + 8 > cmap->length
			|| !_Read(cmap->offset + offset, format, 2)) {
			continue;
		}
		int score = 0;
		bool unicode = platform == 0 || (platform == 3
			&& (encoding == 1 || encoding == 10));
		if (unicode && u16(format) == 12)
			score = 2;
		else if (unicode && u16(format) == 4)
			score = 1;
		if (score > bestScore) {
			bestScore = score;
			best = offset;
		}
	}
	free(records);
	if (bestScore == 0)
		return false;

	unsigned char head[8];
	if (!_Read(cmap->offset + best, head, 8))
		return false;
	int format = u16(head);
	unsigned long length = format == 12 ? u32(head + 4) : u16(head + 2);
	if (length < 16 || best + length > cmap->length)
		return false;
	char* data = (char*)malloc(length);
	if (data == NULL || !_Read(cmap->offset + best, data, length)) {
		free(data);
		return false;
	}
	fCharacterMap.Append(data, length);
	free(data);
	fCharacterMapFormat = format;
	return true;
}


int
FontFile::GlyphFor(unsigned int unicode)
{
	if (!_LoadCharacterMap())
		return 0;
	const unsigned char* p = (const unsigned char*)fCharacterMap.String();
	size_t length = fCharacterMap.Length();
	unsigned long glyph = 0;

	if (fCharacterMapFormat == 12) {
		unsigned long groups = u32(p + 12);
		if (16 + groups * 12 > length)
			return 0;
		unsigned long low = 0;
		unsigned long high = groups;
		while (low < high) {
			unsigned long middle = (low + high) / 2;
			const unsigned char* g = p + 16 + middle * 12;
			if (unicode < u32(g))
				high = middle;
			else if (unicode > u32(g + 4))
				low = middle + 1;
			else {
				glyph = u32(g + 8) + (unicode - u32(g));
				break;
			}
		}
	} else if (fCharacterMapFormat == 4) {
		if (unicode > 0xffff)
			return 0;
		unsigned int segments = u16(p + 6) / 2;
		size_t ends = 14;
		size_t starts = ends + segments * 2 + 2;
		size_t deltas = starts + segments * 2;
		size_t ranges = deltas + segments * 2;
		if (ranges + segments * 2 > length)
			return 0;
		for (unsigned int i = 0; i < segments; i++) {
			if (unicode > u16(p + ends + i * 2))
				continue;
			unsigned int start = u16(p + starts + i * 2);
			if (unicode < start)
				break;
			unsigned int delta = u16(p + deltas + i * 2);
			unsigned int range = u16(p + ranges + i * 2);
			if (range == 0)
				glyph = (unicode + delta) & 0xffff;
			else {
				size_t at = ranges + i * 2 + range + (unicode - start) * 2;
				if (at + 2 > length)
					return 0;
				glyph = u16(p + at);
				if (glyph != 0)
					glyph = (glyph + delta) & 0xffff;
			}
			break;
		}
	}
	return glyph < (unsigned long)fGlyphCount ? (int)glyph : 0;
}


bool
FontFile::_LoadMetrics()
{
	if (!fMetricsLoaded) {
		fMetricsLoaded = true;
		if (!_ReadTable("hmtx", fMetrics) || fMetricCount == 0
			|| (size_t)fMetricCount * 4 > fMetrics.Length()) {
			fMetrics.Clear();
		}
	}
	return fMetrics.Length() > 0;
}


int
FontFile::Advance(int glyph)
{
	if (!_LoadMetrics() || glyph < 0 || glyph >= fGlyphCount)
		return 0;
	int index = glyph < fMetricCount ? glyph : fMetricCount - 1;
	return u16((const unsigned char*)fMetrics.String() + index * 4);
}


bool
FontFile::_GlyphRange(int glyph, unsigned long& offset, unsigned long& length)
{
	if (!fLocationsLoaded) {
		fLocationsLoaded = true;
		size_t needed = (size_t)(fGlyphCount + 1) * (fLocaFormat == 0 ? 2 : 4);
		if (!_ReadTable("loca", fLocations) || fLocations.Length() < needed)
			fLocations.Clear();
	}
	const table* glyf = _Find("glyf");
	if (fLocations.Length() == 0 || glyf == NULL || glyph < 0
		|| glyph >= fGlyphCount) {
		return false;
	}
	const unsigned char* p = (const unsigned char*)fLocations.String();
	unsigned long start, end;
	if (fLocaFormat == 0) {
		start = u16(p + glyph * 2) * 2UL;
		end = u16(p + glyph * 2 + 2) * 2UL;
	} else {
		start = u32(p + glyph * 4);
		end = u32(p + glyph * 4 + 4);
	}
	if (end < start || end > glyf->length)
		return false;
	offset = glyf->offset + start;
	length = end - start;
	return true;
}


// #pragma mark - variable fonts


static double
fixed_value(const unsigned char* p)
{
	unsigned long value = u32(p);
	return value >= 0x80000000UL
		? -((double)(0xffffffffUL - value) + 1) / 65536.0
		: value / 65536.0;
}


// To the 2.14 precision 'fvar' and 'avar' work in.
static double
to_f2dot14(double value)
{
	return floor(value * 16384.0 + 0.5) / 16384.0;
}


void
FontFile::_ResetAxes()
{
	fAxisCount = -1;
	fInstanceCount = 0;
	fInstance = -1;
	for (int i = 0; i < kMaxAxes; i++)
		fCoordinates[i] = 0;
}


bool
FontFile::_LoadAxes()
{
	if (fAxisCount >= 0)
		return fAxisCount > 0;
	fAxisCount = 0;
	fInstanceCount = 0;

	MdBuffer data;
	if (!_ReadTable("fvar", data) || data.Length() < 16)
		return false;
	const unsigned char* p = (const unsigned char*)data.String();
	size_t axes = u16(p + 4);
	int axisCount = u16(p + 8);
	size_t axisSize = u16(p + 10);
	int instanceCount = u16(p + 12);
	size_t instanceSize = u16(p + 14);
	if (axisCount == 0 || axisCount > kMaxAxes || axisSize < 20
		|| instanceSize < 4 + (size_t)axisCount * 4
		|| axes + axisCount * axisSize + instanceCount * instanceSize
			> data.Length()) {
		return false;
	}
	for (int i = 0; i < axisCount; i++) {
		const unsigned char* a = p + axes + i * axisSize;
		fAxes[i].tag = u32(a);
		fAxes[i].minimum = fixed_value(a + 4);
		fAxes[i].normal = fixed_value(a + 8);
		fAxes[i].maximum = fixed_value(a + 12);
		if (fAxes[i].minimum > fAxes[i].normal
			|| fAxes[i].normal > fAxes[i].maximum) {
			return false;
		}
	}
	fAxisCount = axisCount;
	fInstanceCount = instanceCount;
	return true;
}


// A user coordinate on an axis to the normalized one in [-1, 1], through
// the 'avar' map when there is one.
double
FontFile::_Normalize(int index, double value)
{
	const axis& a = fAxes[index];
	if (value < a.minimum)
		value = a.minimum;
	if (value > a.maximum)
		value = a.maximum;
	double n = 0;
	if (value < a.normal)
		n = -(a.normal - value) / (a.normal - a.minimum);
	else if (value > a.normal)
		n = (value - a.normal) / (a.maximum - a.normal);
	n = to_f2dot14(n);

	MdBuffer data;
	if (!_ReadTable("avar", data) || data.Length() < 8)
		return n;
	const unsigned char* p = (const unsigned char*)data.String();
	size_t length = data.Length();
	if (u16(p) != 1 || u16(p + 6) != (unsigned int)fAxisCount)
		return n;
	size_t at = 8;
	for (int i = 0; i < fAxisCount; i++) {
		if (at + 2 > length)
			return n;
		unsigned int pairs = u16(p + at);
		at += 2;
		if (at + pairs * 4 > length)
			return n;
		if (i == index && pairs > 0) {
			const unsigned char* map = p + at;
			double from0 = s16(map) / 16384.0;
			double to0 = s16(map + 2) / 16384.0;
			if (n <= from0)
				return to_f2dot14(to0 + n - from0);
			for (unsigned int k = 1; k < pairs; k++) {
				double from = s16(map + k * 4) / 16384.0;
				double to = s16(map + k * 4 + 2) / 16384.0;
				if (n <= from) {
					if (from == from0)
						return to_f2dot14(to);
					return to_f2dot14(to0
						+ (to - to0) * (n - from0) / (from - from0));
				}
				from0 = from;
				to0 = to;
			}
			return to_f2dot14(to0 + n - from0);
		}
		at += pairs * 4;
	}
	return n;
}


int
FontFile::CountInstances()
{
	_LoadAxes();
	return fInstanceCount;
}


bool
FontFile::GetInstanceName(int index, MdBuffer& out)
{
	out.Clear();
	if (!_LoadAxes() || index < 0 || index >= fInstanceCount)
		return false;
	MdBuffer data;
	if (!_ReadTable("fvar", data))
		return false;
	const unsigned char* p = (const unsigned char*)data.String();
	const unsigned char* instance = p + u16(p + 4) + fAxisCount * u16(p + 10)
		+ index * u16(p + 14);
	return GetName(u16(instance), out);
}


bool
FontFile::SetInstance(int index)
{
	for (int i = 0; i < kMaxAxes; i++)
		fCoordinates[i] = 0;
	fInstance = -1;
	fWeight = fDefaultWeight;
	if (index < 0)
		return true;
	if (!_LoadAxes() || index >= fInstanceCount)
		return false;
	MdBuffer data;
	if (!_ReadTable("fvar", data))
		return false;
	const unsigned char* p = (const unsigned char*)data.String();
	const unsigned char* instance = p + u16(p + 4) + fAxisCount * u16(p + 10)
		+ index * u16(p + 14);
	for (int i = 0; i < fAxisCount; i++) {
		double value = fixed_value(instance + 4 + i * 4);
		fCoordinates[i] = _Normalize(i, value);
		if (fAxes[i].tag == make_tag("wght"))
			fWeight = (int)floor(value + 0.5);
	}
	fInstance = index;
	return true;
}


bool
FontFile::GetPostScriptName(MdBuffer& out)
{
	out.Clear();
	if (fInstance < 0)
		return GetName(6, out);

	MdBuffer data;
	if (_ReadTable("fvar", data)) {
		const unsigned char* p = (const unsigned char*)data.String();
		size_t size = u16(p + 14);
		const unsigned char* instance = p + u16(p + 4)
			+ fAxisCount * u16(p + 10) + fInstance * size;
		if (size >= 6 + (size_t)fAxisCount * 4) {
			unsigned int id = u16(instance + 4 + fAxisCount * 4);
			if (id != 0xffff && GetName(id, out) && out.Length() > 0)
				return true;
		}
	}

	// The prefix name 25 gives, else the family; then the instance's
	// name, both without spaces.
	MdBuffer prefix, style;
	if (!GetName(25, prefix) && !GetName(16, prefix) && !GetName(1, prefix))
		return false;
	GetInstanceName(fInstance, style);
	out.Clear();
	for (size_t i = 0; i < prefix.Length(); i++) {
		if (prefix.String()[i] != ' ')
			out.Append(prefix.String()[i]);
	}
	out.Append('-');
	for (size_t i = 0; i < style.Length(); i++) {
		if (style.String()[i] != ' ')
			out.Append(style.String()[i]);
	}
	return true;
}


// #pragma mark - subsetting


namespace {

struct out_table {
	unsigned long	tag;
	MdBuffer*		data;
};

}	// namespace


bool
FontFile::CanSubset()
{
	if (HasTrueTypeOutlines())
		return !IsVariable();
	if (HasCffOutlines()) {
		MdBuffer none;
		return _SubsetCff(NULL, 0, none, true);
	}
	return false;
}


// A CFF2 font's subset is TrueType, see FontFileCff.cpp.
bool
FontFile::SubsetIsCff() const
{
	return !HasTrueTypeOutlines() && HasTable("CFF ") && !HasTable("CFF2");
}


bool
FontFile::Subset(const int* glyphs, int count, MdBuffer& out)
{
	if (HasTrueTypeOutlines())
		return _SubsetTrueType(glyphs, count, out);
	return _SubsetCff(glyphs, count, out, false);
}


bool
FontFile::_SubsetTrueType(const int* glyphs, int count, MdBuffer& out)
{
	out.Clear();
	if (!HasTrueTypeOutlines() || count <= 0 || !_LoadMetrics())
		return false;

	MdBuffer head, hhea, maxp;
	if (!_ReadTable("head", head) || head.Length() < 54
		|| !_ReadTable("hhea", hhea) || hhea.Length() < 36
		|| !_ReadTable("maxp", maxp) || maxp.Length() < 6) {
		return false;
	}

	// Old glyph -> new glyph, and the new glyphs in order. Composite
	// glyphs add their parts to the end of the list as it is worked
	// through, so parts of parts are found too.
	int* newIndex = (int*)malloc(fGlyphCount * sizeof(int));
	int capacity = count + 64;
	int* order = (int*)malloc(capacity * sizeof(int));
	if (newIndex == NULL || order == NULL) {
		free(newIndex);
		free(order);
		return false;
	}
	for (int i = 0; i < fGlyphCount; i++)
		newIndex[i] = -1;
	int total = 0;
	bool ok = true;
	for (int i = 0; i < count; i++) {
		int glyph = glyphs[i];
		if (glyph < 0 || glyph >= fGlyphCount)
			glyph = 0;
		order[total] = glyph;
		if (newIndex[glyph] < 0)
			newIndex[glyph] = total;
		total++;
	}

	MdBuffer glyf, loca, hmtx;
	const unsigned char* metrics = (const unsigned char*)fMetrics.String();
	size_t metricsLength = fMetrics.Length();
	for (int i = 0; i < total && ok; i++) {
		int glyph = order[i];
		put32(loca, glyf.Length());

		int metric = glyph < fMetricCount ? glyph : fMetricCount - 1;
		put16(hmtx, u16(metrics + metric * 4));
		if (glyph < fMetricCount)
			put16(hmtx, u16(metrics + glyph * 4 + 2));
		else {
			size_t at = fMetricCount * 4 + (glyph - fMetricCount) * 2;
			put16(hmtx, at + 2 <= metricsLength ? u16(metrics + at) : 0);
		}

		unsigned long offset, length;
		if (!_GlyphRange(glyph, offset, length)) {
			ok = false;
			break;
		}
		if (length == 0)
			continue;
		if (length < 10) {
			ok = false;
			break;
		}
		size_t start = glyf.Length();
		char* data = (char*)malloc(length);
		if (data == NULL || !_Read(offset, data, length)) {
			free(data);
			ok = false;
			break;
		}
		glyf.Append(data, length);
		free(data);
		while (glyf.Length() % 4 != 0)
			glyf.Append('\0');

		const unsigned char* g = bytes_of(glyf) + start;
		if (s16(g) >= 0)
			continue;

		// A composite: renumber its parts.
		size_t at = 10;
		for (;;) {
			if (at + 4 > length) {
				ok = false;
				break;
			}
			unsigned int flags = u16(g + at);
			int part = u16(g + at + 2);
			if (part >= fGlyphCount) {
				ok = false;
				break;
			}
			if (newIndex[part] < 0) {
				if (total >= 0xffff) {
					ok = false;
					break;
				}
				if (total >= capacity) {
					capacity *= 2;
					int* grown = (int*)realloc(order, capacity * sizeof(int));
					if (grown == NULL) {
						ok = false;
						break;
					}
					order = grown;
				}
				newIndex[part] = total;
				order[total++] = part;
			}
			set16(glyf, start + at + 2, newIndex[part]);
			// realloc inside Append can have moved the data.
			g = bytes_of(glyf) + start;
			at += 4;
			at += (flags & 0x0001) != 0 ? 4 : 2;
			if ((flags & 0x0008) != 0)
				at += 2;
			else if ((flags & 0x0040) != 0)
				at += 4;
			else if ((flags & 0x0080) != 0)
				at += 8;
			if ((flags & 0x0020) == 0)
				break;
		}
	}
	put32(loca, glyf.Length());
	free(newIndex);
	free(order);
	if (!ok || total > 0xffff)
		return false;

	set16(hhea, 34, total);
	set16(maxp, 4, total);
	return _WriteTrueType(head, hhea, maxp, hmtx, loca, glyf, out);
}


// The subset's tables around the ones given, and the file: head gets long
// offsets in loca and its checksum; post loses the glyph names; the
// character map is empty; OS/2, name and the hinting programs are copied.
bool
FontFile::_WriteTrueType(MdBuffer& head, MdBuffer& hhea, MdBuffer& maxp,
	MdBuffer& hmtx, MdBuffer& loca, MdBuffer& glyf, MdBuffer& out)
{
	out.Clear();
	set32(head, 8, 0);
	set16(head, 50, 1);

	// post format 3: no glyph names.
	MdBuffer post;
	_ReadTable("post", post);
	if (post.Length() >= 32)
		post.Truncate(32);
	else {
		post.Clear();
		for (int i = 0; i < 32; i++)
			post.Append('\0');
	}
	set32(post, 0, 0x00030000UL);

	// A character map with nothing in it: a CIDFontType2 is drawn by glyph
	// index, and the text comes from the PDF's ToUnicode map.
	MdBuffer cmap;
	put16(cmap, 0);
	put16(cmap, 1);
	put16(cmap, 3);
	put16(cmap, 1);
	put32(cmap, 12);
	put16(cmap, 4);
	put16(cmap, 24);
	put16(cmap, 0);
	put16(cmap, 2);			// one segment
	put16(cmap, 2);
	put16(cmap, 0);
	put16(cmap, 0);
	put16(cmap, 0xffff);	// end
	put16(cmap, 0);
	put16(cmap, 0xffff);	// start
	put16(cmap, 1);			// delta
	put16(cmap, 0);			// range offset

	MdBuffer os2, name, cvt, fpgm, prep;
	_ReadTable("OS/2", os2);
	_ReadTable("name", name);
	_ReadTable("cvt ", cvt);
	_ReadTable("fpgm", fpgm);
	_ReadTable("prep", prep);

	// In tag order, as the table directory wants them.
	out_table tables[13];
	int tableCount = 0;
	struct {
		const char*	tag;
		MdBuffer*	data;
	} all[13] = {
		{ "OS/2", &os2 }, { "cmap", &cmap }, { "cvt ", &cvt },
		{ "fpgm", &fpgm }, { "glyf", &glyf }, { "head", &head },
		{ "hhea", &hhea }, { "hmtx", &hmtx }, { "loca", &loca },
		{ "maxp", &maxp }, { "name", &name }, { "post", &post },
		{ "prep", &prep }
	};
	for (int i = 0; i < 13; i++) {
		if (all[i].data->Length() == 0 && strcmp(all[i].tag, "glyf") != 0)
			continue;
		tables[tableCount].tag = make_tag(all[i].tag);
		tables[tableCount].data = all[i].data;
		tableCount++;
	}

	int power = 1;
	int log = 0;
	while (power * 2 <= tableCount) {
		power *= 2;
		log++;
	}
	put32(out, 0x00010000UL);
	put16(out, tableCount);
	put16(out, power * 16);
	put16(out, log);
	put16(out, tableCount * 16 - power * 16);

	size_t headOffset = 0;
	unsigned long offset = 12 + tableCount * 16;
	for (int i = 0; i < tableCount; i++) {
		MdBuffer& data = *tables[i].data;
		put32(out, tables[i].tag);
		put32(out, table_checksum(bytes_of(data), data.Length()));
		put32(out, offset);
		put32(out, data.Length());
		if (tables[i].tag == make_tag("head"))
			headOffset = offset;
		offset += (data.Length() + 3) & ~3UL;
	}
	for (int i = 0; i < tableCount; i++) {
		MdBuffer& data = *tables[i].data;
		out.Append(data.String(), data.Length());
		while (out.Length() % 4 != 0)
			out.Append('\0');
	}

	unsigned long sum = table_checksum(bytes_of(out), out.Length());
	set32(out, headOffset + 8, (0xb1b0afbaUL - sum) & 0xffffffffUL);
	return true;
}
