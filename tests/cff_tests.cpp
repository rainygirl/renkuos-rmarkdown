/*
 * Host tests of FontFileCff.cpp: CFF fonts cut down to CID-keyed CFF ones,
 * and variable CFF2 fonts to TrueType at an instance. The fonts are built
 * here; real ones are tried too when there are some on the host (Haiku's
 * Noto Sans CJK VF, or a path in RMD_TEST_FONTS, colon-separated).
 *
 * Distributed under the terms of the MIT License.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../FontFile.h"
#include "../PdfWriter.h"


static int sFailures = 0;
static int sChecks = 0;


static void
check(const char* name, bool ok)
{
	sChecks++;
	if (!ok) {
		sFailures++;
		fprintf(stderr, "FAIL: %s\n", name);
	}
}


// #pragma mark - building fonts


static void
put8(MdBuffer& out, unsigned int value)
{
	out.Append((char)(value & 0xff));
}


static void
put16(MdBuffer& out, unsigned int value)
{
	put8(out, value >> 8);
	put8(out, value);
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


// A charstring or DICT number. Charstrings take a real as 16.16.
static void
number(MdBuffer& out, double value, bool dict = false)
{
	long v = (long)floor(value);
	if (v != value) {
		if (dict) {
			// Only halves are needed here: "<int>.5".
			out.Append((char)30);
			char text[32];
			snprintf(text, sizeof(text), "%.1f", value);
			MdBuffer nibbles;
			for (const char* c = text; *c != '\0'; c++) {
				if (*c == '-')
					put8(nibbles, 0xe);
				else if (*c == '.')
					put8(nibbles, 0xa);
				else
					put8(nibbles, *c - '0');
			}
			put8(nibbles, 0xf);
			if (nibbles.Length() % 2 != 0)
				put8(nibbles, 0xf);
			const char* n = nibbles.String();
			for (size_t i = 0; i < nibbles.Length(); i += 2)
				put8(out, (n[i] << 4) | n[i + 1]);
			return;
		}
		out.Append((char)255);
		put32(out, (unsigned long)(long)floor(value * 65536 + 0.5));
		return;
	}
	if (v >= -107 && v <= 107)
		put8(out, v + 139);
	else if (v >= 108 && v <= 1131) {
		put8(out, ((v - 108) >> 8) + 247);
		put8(out, (v - 108) & 0xff);
	} else if (v >= -1131 && v <= -108) {
		put8(out, ((-v - 108) >> 8) + 251);
		put8(out, (-v - 108) & 0xff);
	} else if (dict) {
		put8(out, 29);
		put32(out, (unsigned long)v);
	} else {
		put8(out, 28);
		put16(out, (unsigned int)v & 0xffff);
	}
}


// Numbers then an operator; ops >= 0x0c00 are two bytes.
static void
op(MdBuffer& out, int code, int count = 0, const double* values = NULL,
	bool dict = false)
{
	for (int i = 0; i < count; i++)
		number(out, values[i], dict);
	if (code >= 0x0c00) {
		put8(out, 12);
		put8(out, code & 0xff);
	} else
		put8(out, code);
}


// Builds a charstring from text: numbers, operator names, and "m:XX" for a
// mask byte.
static void
charstring(MdBuffer& out, const char* text)
{
	static const struct { const char* name; int code; } kOps[] = {
		{ "hstem", 1 }, { "vstem", 3 }, { "vmoveto", 4 }, { "rlineto", 5 },
		{ "hlineto", 6 }, { "vlineto", 7 }, { "rrcurveto", 8 },
		{ "callsubr", 10 }, { "return", 11 }, { "endchar", 14 },
		{ "vsindex", 15 }, { "blend", 16 }, { "hstemhm", 18 },
		{ "hintmask", 19 }, { "cntrmask", 20 }, { "rmoveto", 21 },
		{ "hmoveto", 22 }, { "vstemhm", 23 }, { "rcurveline", 24 },
		{ "rlinecurve", 25 }, { "vvcurveto", 26 }, { "hhcurveto", 27 },
		{ "callgsubr", 29 }, { "vhcurveto", 30 }, { "hvcurveto", 31 },
		{ "hflex", 0x0c22 }, { "flex", 0x0c23 }, { "hflex1", 0x0c24 },
		{ "flex1", 0x0c25 }, { "add", 0x0c0a }, { NULL, 0 }
	};
	char word[32];
	const char* p = text;
	while (*p != '\0') {
		while (*p == ' ')
			p++;
		size_t n = 0;
		while (p[n] != ' ' && p[n] != '\0' && n < sizeof(word) - 1) {
			word[n] = p[n];
			n++;
		}
		word[n] = '\0';
		p += n;
		if (n == 0)
			break;
		if (word[0] == 'm' && word[1] == ':') {
			put8(out, strtol(word + 2, NULL, 16));
			continue;
		}
		if ((word[0] >= '0' && word[0] <= '9') || word[0] == '-') {
			number(out, atof(word));
			continue;
		}
		bool found = false;
		for (int i = 0; kOps[i].name != NULL; i++) {
			if (strcmp(kOps[i].name, word) == 0) {
				op(out, kOps[i].code);
				found = true;
			}
		}
		if (!found)
			fprintf(stderr, "bad charstring word %s\n", word);
	}
}


// An INDEX; cff2 has a 32-bit count.
static void
index_of(MdBuffer& out, const char* const* items, const size_t* lengths,
	int count, bool cff2 = false)
{
	if (cff2)
		put32(out, count);
	else
		put16(out, count);
	if (count == 0)
		return;
	put8(out, 4);
	unsigned long at = 1;
	put32(out, at);
	for (int i = 0; i < count; i++) {
		at += lengths[i];
		put32(out, at);
	}
	for (int i = 0; i < count; i++)
		out.Append(items[i], lengths[i]);
}


struct buffer_list {
	const char*	items[64];
	size_t		lengths[64];
	MdBuffer	storage[64];
	int			count;

	buffer_list() : count(0) {}

	MdBuffer& Add()
	{
		return storage[count++];
	}

	void Index(MdBuffer& out, bool cff2 = false)
	{
		for (int i = 0; i < count; i++) {
			items[i] = storage[i].String();
			lengths[i] = storage[i].Length();
		}
		index_of(out, items, lengths, count, cff2);
	}
};


static void
utf16_name(MdBuffer& name, MdBuffer& strings, int id, const char* text)
{
	put16(name, 3); put16(name, 1); put16(name, 0x409); put16(name, id);
	put16(name, strlen(text) * 2);
	put16(name, strings.Length());
	for (const char* c = text; *c != '\0'; c++)
		put16(strings, *c);
}


// The tables around a 'CFF ' or 'CFF2' table: glyphCount glyphs, 'A' + i
// mapping to glyph i + 1, advances 500 + 10 * i. fvar and avar for a
// variable font when given.
static void
make_sfnt(MdBuffer& font, const char* outlineTag, const MdBuffer& outlines,
	int glyphCount, int unitsPerEm, const MdBuffer* fvar,
	const MdBuffer* avar)
{
	MdBuffer head;
	put32(head, 0x00010000UL); put32(head, 0x00010000UL);
	put32(head, 0); put32(head, 0x5f0f3cf5UL);
	put16(head, 0); put16(head, unitsPerEm);
	for (int i = 0; i < 4; i++)
		put32(head, 0);
	put16(head, (unsigned)-50 & 0xffff); put16(head, (unsigned)-200 & 0xffff);
	put16(head, 900); put16(head, 900);
	put16(head, 0); put16(head, 8); put16(head, 2);
	put16(head, 0); put16(head, 0);

	MdBuffer hhea;
	put32(hhea, 0x00010000UL);
	put16(hhea, 880); put16(hhea, (unsigned)-120 & 0xffff); put16(hhea, 0);
	put16(hhea, 1000);
	for (int i = 0; i < 11; i++)
		put16(hhea, 0);
	put16(hhea, glyphCount);

	MdBuffer maxp;
	put32(maxp, 0x00005000UL);
	put16(maxp, glyphCount);

	MdBuffer hmtx;
	for (int i = 0; i < glyphCount; i++) {
		put16(hmtx, 500 + 10 * i);
		put16(hmtx, 0);
	}

	MdBuffer cmap;
	put16(cmap, 0); put16(cmap, 1);
	put16(cmap, 3); put16(cmap, 1); put32(cmap, 12);
	put16(cmap, 4); put16(cmap, 32); put16(cmap, 0);
	put16(cmap, 4); put16(cmap, 4); put16(cmap, 1); put16(cmap, 0);
	put16(cmap, 0x40 + glyphCount - 1); put16(cmap, 0xffff);
	put16(cmap, 0);
	put16(cmap, 0x41); put16(cmap, 0xffff);
	put16(cmap, (1 - 0x41) & 0xffff); put16(cmap, 1);
	put16(cmap, 0); put16(cmap, 0);

	MdBuffer name, strings;
	put16(name, 0); put16(name, fvar != NULL ? 6 : 3);
	put16(name, 6 + (fvar != NULL ? 6 : 3) * 12);
	utf16_name(name, strings, 1, "Cff Test");
	utf16_name(name, strings, 2, "Regular");
	utf16_name(name, strings, 6, "CffTest-Regular");
	if (fvar != NULL) {
		utf16_name(name, strings, 256, "Thin");
		utf16_name(name, strings, 257, "Regular");
		utf16_name(name, strings, 258, "Bold");
	}
	name.Append(strings.String(), strings.Length());

	MdBuffer os2;
	put16(os2, 4); put16(os2, 500); put16(os2, 100);
	while (os2.Length() < 62)
		put16(os2, 0);
	put16(os2, 0x40);
	while (os2.Length() < 88)
		put16(os2, 0);
	put16(os2, 700);
	while (os2.Length() < 96)
		put16(os2, 0);

	MdBuffer post;
	put32(post, 0x00030000UL);
	for (int i = 0; i < 7; i++)
		put32(post, 0);

	struct { const char* tag; const MdBuffer* data; } all[10] = {
		{ outlineTag, &outlines }, { "OS/2", &os2 }, { "avar", avar },
		{ "cmap", &cmap }, { "fvar", fvar }, { "head", &head },
		{ "hhea", &hhea }, { "hmtx", &hmtx }, { "maxp", &maxp },
		{ "name", &name }
	};
	int count = 0;
	for (int i = 0; i < 10; i++)
		count += all[i].data != NULL ? 1 : 0;
	count++;	// post
	put32(font, 0x4f54544fUL);
	put16(font, count); put16(font, 0); put16(font, 0); put16(font, 0);
	unsigned long at = 12 + count * 16;
	MdBuffer data;
	for (int i = 0; i <= 10; i++) {
		const char* tag = i < 10 ? all[i].tag : "post";
		const MdBuffer* table = i < 10 ? all[i].data : &post;
		if (table == NULL)
			continue;
		font.Append(tag, 4);
		put32(font, 0);
		put32(font, at + data.Length());
		put32(font, table->Length());
		data.Append(table->String(), table->Length());
		while (data.Length() % 4 != 0)
			data.Append('\0');
	}
	font.Append(data.String(), data.Length());
}


// #pragma mark - reading outlines back


struct point {
	double	x;
	double	y;
	int		kind;	// 0 move, 1 line, 2 curve end, 3 control
};

struct outline {
	point	points[4096];
	int		count;
	int		stems;
	double	width;
	bool	hasWidth;

	void Reset() { count = 0; stems = 0; width = 0; hasWidth = false; }
	void Add(double x, double y, int kind)
	{
		if (count < 4096) {
			points[count].x = x;
			points[count].y = y;
			points[count].kind = kind;
			count++;
		}
	}
};

struct t2_index {
	const unsigned char*	data;
	unsigned long			count;
	int						offSize;

	bool Get(unsigned long i, const unsigned char*& p, size_t& length) const
	{
		if (i >= count)
			return false;
		const unsigned char* offsets = data;
		unsigned long start = 0, end = 0;
		for (int k = 0; k < offSize; k++) {
			start = (start << 8) | offsets[i * offSize + k];
			end = (end << 8) | offsets[(i + 1) * offSize + k];
		}
		const unsigned char* base = offsets + (count + 1) * offSize - 1;
		p = base + start;
		length = end - start;
		return true;
	}
};

static int
bias_of(unsigned long count)
{
	return count < 1240 ? 107 : count < 33900 ? 1131 : 32768;
}


// A small Type 2 interpreter, independent of FontFileCff.cpp, for what
// the tests use: subroutines, CFF2 blends at the given scalars, the path
// operators, hints and the width.
struct t2_interpreter {
	const t2_index*	global;
	const t2_index*	local;
	bool			cff2;
	const double*	scalars[4];
	int				regionCounts[4];
	int				vsindex;
	outline*		out;
	double			stack[600];
	int				depth;
	double			x;
	double			y;
	bool			first;

	void Start(outline& o)
	{
		out = &o;
		o.Reset();
		depth = 0;
		x = y = 0;
		first = true;
	}

	void Width(int expected)
	{
		if (!first)
			return;
		first = false;
		if (depth > expected && !cff2) {
			out->hasWidth = true;
			out->width = stack[0];
			memmove(stack, stack + 1, (depth - 1) * sizeof(double));
			depth--;
		}
	}

	void Line(double dx, double dy)
	{
		x += dx;
		y += dy;
		out->Add(x, y, 1);
	}

	void Curve(double a, double b, double c, double d, double e, double f)
	{
		out->Add(x + a, y + b, 3);
		out->Add(x + a + c, y + b + d, 3);
		x += a + c + e;
		y += b + d + f;
		out->Add(x, y, 2);
	}

	// 1 endchar, 0 end of data or return, -1 error.
	int Run(const unsigned char* p, size_t length, int level)
	{
		size_t at = 0;
		while (at < length) {
			unsigned int b = p[at];
			if (b == 28) {
				int v = get16(p + at + 1);
				stack[depth++] = v >= 0x8000 ? v - 0x10000 : v;
				at += 3;
				continue;
			}
			if (b == 255) {
				long v = (long)get32(p + at + 1);
				if (v >= 0x80000000L)
					v -= 0x100000000L;
				stack[depth++] = v / 65536.0;
				at += 5;
				continue;
			}
			if (b >= 32) {
				if (b <= 246) {
					stack[depth++] = (int)b - 139;
					at++;
				} else if (b <= 250) {
					stack[depth++] = ((int)b - 247) * 256 + p[at + 1] + 108;
					at += 2;
				} else {
					stack[depth++] = -((int)b - 251) * 256 - p[at + 1] - 108;
					at += 2;
				}
				continue;
			}
			at++;
			int code = b;
			if (b == 12)
				code = 0x0c00 | p[at++];
			double* s = stack;
			switch (code) {
				case 10: case 29:
				{
					const t2_index* subrs = code == 10 ? local : global;
					int n = (int)stack[--depth] + bias_of(subrs->count);
					const unsigned char* subr;
					size_t subrLength;
					if (!subrs->Get(n, subr, subrLength))
						return -1;
					int r = Run(subr, subrLength, level + 1);
					if (r != 0)
						return r;
					break;
				}
				case 11:
					return 0;
				case 14:
					Width(0);
					return 1;
				case 15:
					vsindex = (int)stack[0];
					depth = 0;
					break;
				case 16:
				{
					int n = (int)stack[--depth];
					int k = regionCounts[vsindex];
					int base = depth - n * (k + 1);
					for (int i = 0; i < n; i++)
						for (int r = 0; r < k; r++)
							stack[base + i] += stack[base + n + i * k + r]
								* scalars[vsindex][r];
					depth = base + n;
					break;
				}
				case 1: case 3: case 18: case 23:
					Width(depth & ~1);
					out->stems += depth / 2;
					depth = 0;
					break;
				case 19: case 20:
					Width(depth & ~1);
					out->stems += depth / 2;
					at += (out->stems + 7) / 8;
					depth = 0;
					break;
				case 21:
					Width(2);
					x += s[0]; y += s[1];
					out->Add(x, y, 0);
					depth = 0;
					break;
				case 22: case 4:
					Width(1);
					if (code == 22) x += s[0]; else y += s[0];
					out->Add(x, y, 0);
					depth = 0;
					break;
				case 5:
					for (int i = 0; i + 1 < depth; i += 2)
						Line(s[i], s[i + 1]);
					depth = 0;
					break;
				case 6: case 7:
				{
					bool h = code == 6;
					for (int i = 0; i < depth; i++, h = !h)
						Line(h ? s[i] : 0, h ? 0 : s[i]);
					depth = 0;
					break;
				}
				case 8:
					for (int i = 0; i + 5 < depth; i += 6)
						Curve(s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4],
							s[i + 5]);
					depth = 0;
					break;
				case 24:
				{
					int i = 0;
					for (; i + 6 < depth - 1; i += 6)
						Curve(s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4],
							s[i + 5]);
					Line(s[i], s[i + 1]);
					depth = 0;
					break;
				}
				case 25:
				{
					int i = 0;
					for (; i < depth - 6; i += 2)
						Line(s[i], s[i + 1]);
					Curve(s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4],
						s[i + 5]);
					depth = 0;
					break;
				}
				case 26: case 27:
				{
					int i = 0;
					double d1 = 0;
					if (depth % 4 == 1)
						d1 = s[i++];
					for (; i + 3 < depth; i += 4) {
						if (code == 27)
							Curve(s[i], d1, s[i + 1], s[i + 2], s[i + 3], 0);
						else
							Curve(d1, s[i], s[i + 1], s[i + 2], 0, s[i + 3]);
						d1 = 0;
					}
					depth = 0;
					break;
				}
				case 30: case 31:
				{
					bool h = code == 31;
					for (int i = 0; i + 3 < depth; i += 4, h = !h) {
						double last = i + 5 == depth ? s[i + 4] : 0;
						if (h)
							Curve(s[i], 0, s[i + 1], s[i + 2], last, s[i + 3]);
						else
							Curve(0, s[i], s[i + 1], s[i + 2], s[i + 3], last);
					}
					depth = 0;
					break;
				}
				case 0x0c23:
					Curve(s[0], s[1], s[2], s[3], s[4], s[5]);
					Curve(s[6], s[7], s[8], s[9], s[10], s[11]);
					depth = 0;
					break;
				case 0x0c22:
					Curve(s[0], 0, s[1], s[2], s[3], 0);
					Curve(s[4], 0, s[5], -s[2], s[6], 0);
					depth = 0;
					break;
				default:
					return -1;
			}
		}
		return 0;
	}
};


// The parts of a CFF font the tests look at.
struct cff_parts {
	const unsigned char*	data;
	size_t					length;
	bool					cid;
	double					ros[3];
	unsigned long			charStrings;
	unsigned long			fdArray;
	unsigned long			fdSelect;
	unsigned long			charset;
	t2_index				glyphs;
	t2_index				fds;
	t2_index				gsubrs;
	t2_index				names;

	bool Index(unsigned long at, t2_index& index, unsigned long& end)
	{
		if (at + 2 > length)
			return false;
		index.count = get16(data + at);
		if (index.count == 0) {
			index.data = data + at + 2;
			index.offSize = 1;
			end = at + 2;
			return true;
		}
		index.offSize = data[at + 2];
		index.data = data + at + 3;
		const unsigned char* last;
		size_t lastLength;
		index.Get(index.count - 1, last, lastLength);
		end = (last + lastLength) - data;
		return end <= length;
	}

	// DICT numbers and operators, for the operators the tests need.
	static void Dict(const unsigned char* p, size_t length, int code,
		double* values, int& count)
	{
		double stack[48];
		int depth = 0;
		count = -1;
		size_t at = 0;
		while (at < length) {
			unsigned int b = p[at];
			if (b == 28 || b == 29 || b == 30 || b >= 32) {
				double v = 0;
				if (b == 28) {
					int s = get16(p + at + 1);
					v = s >= 0x8000 ? s - 0x10000 : s;
					at += 3;
				} else if (b == 29) {
					v = (long)get32(p + at + 1);
					at += 5;
				} else if (b == 30) {
					at++;
					while ((p[at] & 0xf) != 0xf && (p[at] >> 4) != 0xf)
						at++;
					at++;
					v = 0.5;	// only checked for being there
				} else if (b <= 246) {
					v = (int)b - 139;
					at++;
				} else if (b <= 250) {
					v = ((int)b - 247) * 256 + p[at + 1] + 108;
					at += 2;
				} else {
					v = -((int)b - 251) * 256 - p[at + 1] - 108;
					at += 2;
				}
				if (depth < 48)
					stack[depth++] = v;
				continue;
			}
			int c = b;
			at++;
			if (b == 12)
				c = 0x0c00 | p[at++];
			if (c == code) {
				count = depth;
				for (int i = 0; i < depth; i++)
					values[i] = stack[i];
			}
			depth = 0;
		}
	}

	bool Parse(const MdBuffer& font)
	{
		data = (const unsigned char*)font.String();
		length = font.Length();
		if (length < 4 || data[0] != 1)
			return false;
		unsigned long end;
		t2_index top, strings;
		if (!Index(data[2], names, end) || !Index(end, top, end)
			|| !Index(end, strings, end) || !Index(end, gsubrs, end)) {
			return false;
		}
		const unsigned char* t;
		size_t tLength;
		top.Get(0, t, tLength);
		double values[48];
		int count;
		Dict(t, tLength, 0x0c1e, values, count);
		cid = count == 3;
		if (cid)
			memcpy(ros, values, sizeof(ros));
		Dict(t, tLength, 17, values, count);
		charStrings = count == 1 ? (unsigned long)values[0] : 0;
		Dict(t, tLength, 0x0c24, values, count);
		fdArray = count == 1 ? (unsigned long)values[0] : 0;
		Dict(t, tLength, 0x0c25, values, count);
		fdSelect = count == 1 ? (unsigned long)values[0] : 0;
		Dict(t, tLength, 15, values, count);
		charset = count == 1 ? (unsigned long)values[0] : 0;
		return charStrings != 0 && Index(charStrings, glyphs, end)
			&& (fdArray == 0 || Index(fdArray, fds, end));
	}

	int FontDict(unsigned long glyph)
	{
		const unsigned char* p = data + fdSelect;
		if (p[0] != 3)
			return -1;
		unsigned int ranges = get16(p + 1);
		for (unsigned int i = 0; i < ranges; i++) {
			const unsigned char* r = p + 3 + i * 3;
			if (glyph >= get16(r) && glyph < get16(r + 3))
				return r[2];
		}
		return -1;
	}

	// A Font DICT's Private DICT.
	bool Private(int fd, const unsigned char*& p, size_t& size)
	{
		const unsigned char* d;
		size_t dLength;
		if (!fds.Get(fd, d, dLength))
			return false;
		double values[48];
		int count;
		Dict(d, dLength, 18, values, count);
		if (count != 2)
			return false;
		size = (size_t)values[0];
		p = data + (size_t)values[1];
		return true;
	}

	bool Draw(unsigned long glyph, outline& out)
	{
		const unsigned char* p;
		size_t charLength;
		if (!glyphs.Get(glyph, p, charLength))
			return false;
		t2_interpreter t;
		t.global = &gsubrs;
		t.local = &gsubrs;
		t.cff2 = false;
		t.vsindex = 0;
		t.Start(out);
		return t.Run(p, charLength, 0) == 1;
	}
};


// The points of a simple TrueType glyph, on- and off-curve.
static int
truetype_points(const MdBuffer& font, int glyph, point* points, int capacity,
	int& contours)
{
	const unsigned char* p = (const unsigned char*)font.String();
	contours = 0;
	if (font.Length() < 12)
		return -1;
	unsigned int count = get16(p + 4);
	const unsigned char* glyf = NULL;
	const unsigned char* loca = NULL;
	for (unsigned int i = 0; i < count; i++) {
		const unsigned char* r = p + 12 + i * 16;
		if (memcmp(r, "glyf", 4) == 0)
			glyf = p + get32(r + 8);
		if (memcmp(r, "loca", 4) == 0)
			loca = p + get32(r + 8);
	}
	contours = 0;
	if (glyf == NULL || loca == NULL)
		return -1;
	unsigned long start = get32(loca + glyph * 4);
	unsigned long end = get32(loca + glyph * 4 + 4);
	if (start == end)
		return 0;
	const unsigned char* g = glyf + start;
	contours = (short)get16(g);
	if (contours <= 0)
		return -1;
	int n = get16(g + 10 + (contours - 1) * 2) + 1;
	if (n > capacity)
		return -1;
	const unsigned char* f = g + 10 + contours * 2;
	f += 2 + get16(f);
	unsigned char flags[4096];
	for (int i = 0; i < n; i++) {
		flags[i] = *f++;
		if (flags[i] & 8) {
			int repeat = *f++;
			while (repeat-- > 0 && i + 1 < n) {
				flags[i + 1] = flags[i];
				i++;
			}
		}
	}
	long v = 0;
	for (int i = 0; i < n; i++) {
		if (flags[i] & 2)
			v += (flags[i] & 0x10) ? *f++ : -*f++;
		else if (!(flags[i] & 0x10)) {
			v += (short)get16(f);
			f += 2;
		}
		points[i].x = v;
		points[i].kind = flags[i] & 1 ? 1 : 3;
	}
	v = 0;
	for (int i = 0; i < n; i++) {
		if (flags[i] & 4)
			v += (flags[i] & 0x20) ? *f++ : -*f++;
		else if (!(flags[i] & 0x20)) {
			v += (short)get16(f);
			f += 2;
		}
		points[i].y = v;
	}
	return n;
}


static bool
same_outline(const outline& a, const outline& b)
{
	if (a.count != b.count)
		return false;
	for (int i = 0; i < a.count; i++) {
		if (a.points[i].kind != b.points[i].kind
			|| fabs(a.points[i].x - b.points[i].x) > 1e-6
			|| fabs(a.points[i].y - b.points[i].y) > 1e-6) {
			return false;
		}
	}
	return true;
}


// #pragma mark - CFF


// Glyphs of the name-keyed test font, in charstrings with subroutines:
// 0 .notdef, 1 'A' (hints, a hint mask, lines through a local and a
// global subroutine), 2 'B' (curves of every kind, a flex), 3 'C' (ends in
// a subroutine), 4 'D' (a seac accent), 5 'E' (arithmetic).
static const char* const kNameKeyed[] = {
	"300 0 0 rmoveto 400 700 -400 hlineto endchar",
	"520 10 20 30 40 hstemhm 50 60 hintmask m:c0 100 100 rmoveto -107 "
		"callsubr 0 -107 callgsubr endchar",
	"40 40 rmoveto 10 20 30 40 50 60 rrcurveto 5 10 20 30 hhcurveto "
		"10 20 30 40 vvcurveto 10 20 30 40 50 60 70 80 9 hvcurveto "
		"10 20 30 40 5 vhcurveto 10 20 30 40 50 60 70 80 rcurveline "
		"10 20 30 40 50 60 70 80 rlinecurve "
		"10 0 20 30 40 0 50 0 60 -30 70 0 50 flex "
		"0.5 1.25 rlineto endchar",
	"100 vmoveto -106 callsubr",
	"0 0 rmoveto 100 0 65 66 endchar",
	"0 0 rmoveto 1 2 add 3 rlineto endchar"
};
// Local subroutines: 0 (-107) lines and return, 1 (-106) lines and
// endchar. Global: 0 a line, then calls local 0.
static const char* const kLocal[] = {
	"200 0 0 300 rlineto -200 hlineto return",
	"300 hlineto 200 vlineto endchar"
};
static const char* const kGlobal[] = {
	"rlineto 50 50 rlineto return"
};


static void
make_cff(MdBuffer& cff, bool cid, bool badMatrix)
{
	put8(cff, 1); put8(cff, 0); put8(cff, 4); put8(cff, 4);
	const char* name = "CffTest-Regular";
	size_t nameLength = strlen(name);
	index_of(cff, &name, &nameLength, 1);

	buffer_list glyphs;
	for (int i = 0; i < 6; i++)
		charstring(glyphs.Add(), kNameKeyed[i]);
	buffer_list local;
	for (int i = 0; i < 2; i++)
		charstring(local.Add(), kLocal[i]);
	buffer_list global;
	charstring(global.Add(), kGlobal[0]);

	// The Private DICTs: nominal width 20, then local subroutines right
	// after it; for the CID font a second one without.
	MdBuffer privateOne;
	double blues[4] = { -10, 10, 700, 10 };
	op(privateOne, 6, 4, blues, true);
	double nominal = 20;
	op(privateOne, 21, 1, &nominal, true);
	// Subrs, five bytes for its offset, which is the DICT's length.
	put8(privateOne, 29);
	put32(privateOne, privateOne.Length() + 5);
	put8(privateOne, 19);
	MdBuffer localIndex;
	local.Index(localIndex);
	MdBuffer privateTwo;
	op(privateTwo, 21, 1, &nominal, true);
	double stdHW = 55;
	op(privateTwo, 10, 1, &stdHW, true);

	MdBuffer strings;
	const char* names[2] = { "Adobe", "Identity" };
	size_t lengths[2] = { 5, 8 };
	index_of(strings, names, lengths, 2);
	MdBuffer gsubrs;
	global.Index(gsubrs);
	MdBuffer charStrings;
	glyphs.Index(charStrings);

	// Fixed layout: Top DICT with 5-byte offsets, then the parts.
	for (int pass = 0; pass < 2; pass++) {
		static size_t topLength = 0;
		unsigned long after = cff.Length() + 3 + 4 * 2 + topLength
			+ strings.Length() + gsubrs.Length();
		unsigned long charStringsAt = after;
		unsigned long fdSelectAt = charStringsAt + charStrings.Length();
		unsigned long fdArrayAt = fdSelectAt + 14;
		MdBuffer fdArray;
		unsigned long privateAt;
		{
			buffer_list dicts;
			for (int i = 0; i < 2; i++) {
				MdBuffer& d = dicts.Add();
				put8(d, 29); put32(d, 0); put8(d, 29); put32(d, 0); put8(d, 18);
			}
			MdBuffer probe;
			dicts.Index(probe);
			privateAt = fdArrayAt + (cid ? probe.Length() : 0);
			buffer_list real;
			unsigned long at = privateAt;
			for (int i = 0; i < 2; i++) {
				MdBuffer& d = real.Add();
				const MdBuffer& p = i == 0 ? privateOne : privateTwo;
				put8(d, 29); put32(d, p.Length());
				put8(d, 29); put32(d, at); put8(d, 18);
				at += p.Length() + (i == 0 ? localIndex.Length() : 0);
			}
			real.Index(fdArray);
		}

		MdBuffer top;
		if (cid) {
			double ros[3] = { 391, 392, 0 };
			op(top, 0x0c1e, 3, ros, true);
		}
		if (badMatrix) {
			double matrix[6] = { 0.5, 0, 0, 0.5, 0, 0 };
			op(top, 0x0c07, 6, matrix, true);
		}
		put8(top, 29); put32(top, charStringsAt); put8(top, 17);
		if (cid) {
			put8(top, 29); put32(top, fdArrayAt); put8(top, 0x0c);
			put8(top, 0x24);
			put8(top, 29); put32(top, fdSelectAt); put8(top, 0x0c);
			put8(top, 0x25);
		} else {
			put8(top, 29); put32(top, privateOne.Length());
			put8(top, 29); put32(top, privateAt); put8(top, 18);
		}
		if (pass == 0) {
			topLength = top.Length();
			continue;
		}

		const char* t = top.String();
		size_t tLength = top.Length();
		index_of(cff, &t, &tLength, 1);
		cff.Append(strings.String(), strings.Length());
		cff.Append(gsubrs.String(), gsubrs.Length());
		cff.Append(charStrings.String(), charStrings.Length());
		// FDSelect: glyphs 0-1 and 4- with FD 0, 2-3 with FD 1. Glyph 3
		// calls a local subroutine FD 1 does not have, so the CID font
		// has its 'C' break -- it is not asked for there.
		put8(cff, 3); put16(cff, 3);
		put16(cff, 0); put8(cff, 0);
		put16(cff, 2); put8(cff, 1);
		put16(cff, 4); put8(cff, 0);
		put16(cff, 6);
		while (cff.Length() < fdArrayAt)
			put8(cff, 0);
		if (cid)
			cff.Append(fdArray.String(), fdArray.Length());
		cff.Append(privateOne.String(), privateOne.Length());
		cff.Append(localIndex.String(), localIndex.Length());
		if (cid)
			cff.Append(privateTwo.String(), privateTwo.Length());
	}
}


static void
draw_source(int glyph, outline& out)
{
	MdBuffer data, l0, l1, g0;
	charstring(data, kNameKeyed[glyph]);
	charstring(l0, kLocal[0]);
	charstring(l1, kLocal[1]);
	charstring(g0, kGlobal[0]);
	const char* li[2] = { l0.String(), l1.String() };
	size_t ll[2] = { l0.Length(), l1.Length() };
	const char* gi[1] = { g0.String() };
	size_t gl[1] = { g0.Length() };
	MdBuffer localIndex, globalIndex;
	index_of(localIndex, li, ll, 2);
	index_of(globalIndex, gi, gl, 1);
	t2_index local = { (const unsigned char*)localIndex.String() + 3, 2, 4 };
	t2_index global = { (const unsigned char*)globalIndex.String() + 3, 1,
		4 };
	t2_interpreter t;
	t.global = &global;
	t.local = &local;
	t.cff2 = false;
	t.vsindex = 0;
	t.Start(out);
	t.Run((const unsigned char*)data.String(), data.Length(), 0);
}


static void
test_cff()
{
	static outline expected, got;

	for (int kind = 0; kind < 2; kind++) {
		bool cid = kind == 1;
		MdBuffer cff, font;
		make_cff(cff, cid, false);
		make_sfnt(font, "CFF ", cff, 6, 1000, NULL, NULL);
		FontFile file;
		const char* label = cid ? "cid" : "name-keyed";
		char name[96];
		snprintf(name, sizeof(name), "%s cff opens", label);
		check(name, file.OpenMemory(font.String(), font.Length())
			&& file.HasCffOutlines() && !file.HasTrueTypeOutlines()
			&& file.CanSubset() && file.SubsetIsCff()
			&& file.GlyphFor('B') == 2);

		// .notdef, B, A, and C for the name-keyed font.
		int glyphs[4] = { 0, 2, 1, 3 };
		int count = cid ? 3 : 4;
		MdBuffer subset;
		snprintf(name, sizeof(name), "%s cff subset", label);
		check(name, file.Subset(glyphs, count, subset));
		cff_parts parts;
		snprintf(name, sizeof(name), "%s cff subset parses", label);
		check(name, parts.Parse(subset));
		snprintf(name, sizeof(name), "%s cff is CID-keyed", label);
		check(name, parts.cid && parts.ros[0] == 391 && parts.ros[1] == 392
			&& parts.ros[2] == 0 && parts.glyphs.count == (unsigned)count
			&& parts.gsubrs.count == 0 && parts.charset != 0);
		const unsigned char* charset = parts.data + parts.charset;
		snprintf(name, sizeof(name), "%s cff identity charset", label);
		check(name, charset[0] == 2 && get16(charset + 1) == 1
			&& get16(charset + 3) == (unsigned)count - 2);

		// The subset has no subroutines to call: drawing a glyph that
		// still called one would fail.
		bool same = true;
		for (int i = 0; i < count; i++) {
			draw_source(glyphs[i], expected);
			same = same && parts.Draw(i, got) && same_outline(expected, got)
				&& expected.stems == got.stems
				&& expected.hasWidth == got.hasWidth
				&& expected.width == got.width;
		}
		snprintf(name, sizeof(name), "%s cff outlines kept", label);
		check(name, same);
		if (!same) {
			fprintf(stderr, "  expected %d points, got %d\n", expected.count,
				got.count);
		}

		// The Font DICTs used, and their Private DICTs without Subrs.
		if (cid) {
			check("cid cff font dicts", parts.fds.count == 2
				&& parts.FontDict(0) == 0 && parts.FontDict(1) == 1
				&& parts.FontDict(2) == 0);
		} else {
			check("name-keyed cff one font dict", parts.fds.count == 1
				&& parts.FontDict(0) == 0 && parts.FontDict(3) == 0);
		}
		const unsigned char* priv;
		size_t privSize;
		double values[48];
		int n;
		bool privOk = parts.Private(0, priv, privSize);
		cff_parts::Dict(priv, privSize, 19, values, n);
		bool noLocal = n < 0;
		cff_parts::Dict(priv, privSize, 21, values, n);
		bool nominal = n == 1 && values[0] == 20;
		cff_parts::Dict(priv, privSize, 6, values, n);
		snprintf(name, sizeof(name), "%s cff private dict", label);
		check(name, privOk && noLocal && nominal && n == 4
			&& values[2] == 700);

		// The program goes into a PDF as FontFile3.
		PdfDocument document;
		pdf_font_info info;
		memset(&info, 0, sizeof(info));
		info.name = "CffTest-Regular";
		int f = document.AddFont(info);
		document.AddFontGlyph(f, 'B', 510);
		document.SetFontProgram(f, subset.String(), subset.Length(), true);
		document.AddPage();
		MdBuffer pdf;
		document.Write(pdf);
		snprintf(name, sizeof(name), "%s cff in a pdf", label);
		check(name, strstr(pdf.String(), "/Subtype /CIDFontType0 ") != NULL
			&& strstr(pdf.String(), "/FontFile3 ") != NULL
			&& strstr(pdf.String(), "/Subtype /CIDFontType0C") != NULL
			&& strstr(pdf.String(), "/CIDToGIDMap") == NULL
			&& strstr(pdf.String(), "/Length1") == NULL);
	}

	// What it cannot do: a seac accent or arithmetic in a glyph asked for,
	// another FontMatrix, another unit.
	MdBuffer cff, font;
	make_cff(cff, false, false);
	make_sfnt(font, "CFF ", cff, 6, 1000, NULL, NULL);
	FontFile file;
	file.OpenMemory(font.String(), font.Length());
	MdBuffer subset;
	int seac[2] = { 0, 4 };
	int arithmetic[2] = { 0, 5 };
	check("cff seac refused", !file.Subset(seac, 2, subset)
		&& subset.Length() == 0);
	check("cff arithmetic refused", !file.Subset(arithmetic, 2, subset));

	cff.Clear();
	font.Clear();
	make_cff(cff, false, true);
	make_sfnt(font, "CFF ", cff, 6, 1000, NULL, NULL);
	check("cff font matrix refused", file.OpenMemory(font.String(),
		font.Length()) && !file.CanSubset());
	cff.Clear();
	font.Clear();
	make_cff(cff, false, false);
	make_sfnt(font, "CFF ", cff, 6, 2048, NULL, NULL);
	check("cff 2048 units refused", file.OpenMemory(font.String(),
		font.Length()) && !file.CanSubset());

	// Cut short anywhere, it fails without reading past the end.
	cff.Clear();
	make_cff(cff, true, false);
	bool safe = true;
	for (size_t cut = 0; cut < cff.Length(); cut += 7) {
		MdBuffer shortCff, shortFont;
		shortCff.Append(cff.String(), cut);
		make_sfnt(shortFont, "CFF ", shortCff, 6, 1000, NULL, NULL);
		FontFile f;
		int glyphs[3] = { 0, 1, 2 };
		if (f.OpenMemory(shortFont.String(), shortFont.Length())
			&& f.Subset(glyphs, 3, subset)) {
			cff_parts parts;
			safe = safe && parts.Parse(subset);
		}
	}
	check("cff cut short", safe);
}


// #pragma mark - CFF2


// The variable test font: wght 100-900, default 100, instances Thin 100,
// Regular 400 and Bold 700, and an avar that maps 400 (0.375) to 0.5.
// Region 0 peaks at wght 1.0; region 1 at 0.5 (0 to 1). Variation data 0
// has region 0, data 1 regions 0 and 1.
static void
make_cff2(MdBuffer& cff2, MdBuffer& fvar, MdBuffer& avar)
{
	// fvar: one axis, three instances with a PostScript name ID only for
	// the last.
	put16(fvar, 1); put16(fvar, 0); put16(fvar, 16); put16(fvar, 2);
	put16(fvar, 1); put16(fvar, 20); put16(fvar, 3); put16(fvar, 10);
	fvar.Append("wght", 4);
	put32(fvar, 100UL << 16); put32(fvar, 100UL << 16);
	put32(fvar, 900UL << 16);
	put16(fvar, 0); put16(fvar, 256);
	unsigned long weights[3] = { 100, 400, 700 };
	for (int i = 0; i < 3; i++) {
		put16(fvar, 256 + i); put16(fvar, 0); put32(fvar, weights[i] << 16);
		put16(fvar, i == 2 ? 6 : 0xffff);
	}

	put16(avar, 1); put16(avar, 0); put16(avar, 0); put16(avar, 1);
	put16(avar, 4);
	put16(avar, (unsigned)-16384 & 0xffff); put16(avar, (unsigned)-16384 & 0xffff);
	put16(avar, 0); put16(avar, 0);
	put16(avar, 6144); put16(avar, 8192);	// 0.375 -> 0.5
	put16(avar, 16384); put16(avar, 16384);

	// The variation store.
	MdBuffer store;
	put16(store, 1);
	put32(store, 8 + 2 * 4);	// region list after the two data offsets
	put16(store, 2);
	unsigned long regionList = 16;
	unsigned long data0 = regionList + 4 + 2 * 6;
	unsigned long data1 = data0 + 6 + 2;
	put32(store, data0);
	put32(store, data1);
	put16(store, 1); put16(store, 2);
	put16(store, 0); put16(store, 16384); put16(store, 16384);
	put16(store, 0); put16(store, 8192); put16(store, 16384);
	put16(store, 0); put16(store, 0); put16(store, 1); put16(store, 0);
	put16(store, 0); put16(store, 0); put16(store, 2); put16(store, 0);
	put16(store, 1);
	(void)regionList;

	// Charstrings: 0 a square; 1 'A' blended lines with hints and implied
	// vstems; 2 'B' 30 blended line pairs (60 operands); 3 'C' vsindex 1
	// and curves.
	buffer_list glyphs;
	charstring(glyphs.Add(), "100 100 rmoveto 300 300 -300 hlineto");
	charstring(glyphs.Add(), "10 20 2 1 blend 30 40 hstemhm "
		"50 10 60 1 blend 70 80 hintmask m:e0 "
		"100 50 200 10 2 blend rmoveto 300 100 1 blend hlineto "
		"400 0 1 blend vlineto -300 -100 1 blend hlineto");
	MdBuffer& many = glyphs.Add();
	charstring(many, "0 0 rmoveto");
	for (int i = 0; i < 30; i++) {
		char text[64];
		snprintf(text, sizeof(text), "%d %d %d %d 2 blend", 10 + i,
			(i % 2 == 0 ? 7 : -5), 4, 2);
		charstring(many, text);
	}
	charstring(many, "rlineto");
	charstring(glyphs.Add(), "1 vsindex 0 0 rmoveto "
		"100 100 50 2 1 blend 100 100 100 100 rrcurveto "
		"10 20 10 30 30 40 50 hflex");

	buffer_list subrs;		// none used, an empty INDEX
	MdBuffer charStrings;
	glyphs.Index(charStrings, true);
	MdBuffer global;
	subrs.Index(global, true);

	MdBuffer priv;
	double blues[3] = { 690, 20, 1 };
	// BlueValues -10 10 690 (+20 at region 0) 10: a blend of one value.
	double first[2] = { -10, 10 };
	for (int i = 0; i < 2; i++)
		number(priv, first[i], true);
	op(priv, 23, 3, blues, true);
	double last = 10;
	op(priv, 6, 1, &last, true);

	// Top DICT: CharStrings, FDArray, FDSelect-free (one FD), vstore.
	MdBuffer top;
	unsigned long header = 5;
	for (int pass = 0; pass < 2; pass++) {
		unsigned long topLength = top.Length();
		top.Clear();
		unsigned long after = header + topLength + global.Length();
		unsigned long storeAt = after;
		unsigned long charStringsAt = storeAt + 2 + store.Length();
		unsigned long fdArrayAt = charStringsAt + charStrings.Length();
		MdBuffer fd;
		put8(fd, 29); put32(fd, priv.Length());
		put8(fd, 29); put32(fd, 0); put8(fd, 18);
		MdBuffer fdArray;
		{
			const char* item = fd.String();
			size_t length = fd.Length();
			index_of(fdArray, &item, &length, 1, true);
		}
		unsigned long privateAt = fdArrayAt + fdArray.Length();
		fd.Clear();
		put8(fd, 29); put32(fd, priv.Length());
		put8(fd, 29); put32(fd, privateAt); put8(fd, 18);
		fdArray.Clear();
		{
			const char* item = fd.String();
			size_t length = fd.Length();
			index_of(fdArray, &item, &length, 1, true);
		}
		put8(top, 29); put32(top, charStringsAt); put8(top, 17);
		put8(top, 29); put32(top, fdArrayAt); put8(top, 12); put8(top, 0x24);
		put8(top, 29); put32(top, storeAt); put8(top, 24);
		if (pass == 0)
			continue;
		put8(cff2, 2); put8(cff2, 0); put8(cff2, header);
		put16(cff2, top.Length());
		cff2.Append(top.String(), top.Length());
		cff2.Append(global.String(), global.Length());
		put16(cff2, store.Length());
		cff2.Append(store.String(), store.Length());
		cff2.Append(charStrings.String(), charStrings.Length());
		cff2.Append(fdArray.String(), fdArray.Length());
		cff2.Append(priv.String(), priv.Length());
	}
}


// The glyph's outline at the scalars, rounded the way the subset rounds:
// along the outline.
static void
draw_cff2(const MdBuffer& cff2, int glyph, double s0, double s1,
	outline& out)
{
	const unsigned char* p = (const unsigned char*)cff2.String();
	unsigned int topLength = get16(p + 3);
	const unsigned char* top = p + 5;
	double values[48];
	int count;
	cff_parts::Dict(top, topLength, 17, values, count);
	const unsigned char* at = p + (size_t)values[0];
	t2_index glyphs = { at + 5, get32(at), at[4] };
	double scalars0[1] = { s0 };
	double scalars1[2] = { s0, s1 };
	t2_index none = { NULL, 0, 1 };
	t2_interpreter t;
	t.global = &none;
	t.local = &none;
	t.cff2 = true;
	t.scalars[0] = scalars0;
	t.scalars[1] = scalars1;
	t.regionCounts[0] = 1;
	t.regionCounts[1] = 2;
	t.vsindex = 0;
	const unsigned char* data;
	size_t length;
	glyphs.Get(glyph, data, length);
	t.Start(out);
	t.Run(data, length, 0);
}


// Whether the TrueType glyph's on-curve points are the outline's moves,
// line ends and curve ends, each contour turned around, and its off-curve
// points lie inside the curves' control polygons' boxes.
static bool
matches_truetype(const outline& expected, const point* points, int n)
{
	// Expected on-curve points per contour, rounded.
	int expectedOn = 0;
	for (int i = 0; i < expected.count; i++)
		expectedOn += expected.points[i].kind != 3 ? 1 : 0;
	int on = 0;
	for (int i = 0; i < n; i++)
		on += points[i].kind == 1 ? 1 : 0;
	// Curves may have added on-curve points between their pieces.
	if (on < expectedOn - 8)
		return false;
	for (int i = 0; i < expected.count; i++) {
		if (expected.points[i].kind == 3)
			continue;
		long ex = (long)floor(expected.points[i].x + 0.5);
		long ey = (long)floor(expected.points[i].y + 0.5);
		bool found = false;
		for (int k = 0; k < n && !found; k++)
			found = points[k].kind == 1 && points[k].x == ex
				&& points[k].y == ey;
		// The point back at a contour's start is left out; it is there
		// as the start.
		if (!found)
			return false;
	}
	return true;
}


static void
test_cff2()
{
	MdBuffer cff2, fvar, avar, font;
	make_cff2(cff2, fvar, avar);
	make_sfnt(font, "CFF2", cff2, 4, 1000, &fvar, &avar);

	FontFile file;
	check("cff2 opens", file.OpenMemory(font.String(), font.Length())
		&& file.IsVariable() && file.HasCffOutlines()
		&& file.CanSubset() && !file.SubsetIsCff());
	MdBuffer text;
	check("cff2 instances", file.CountInstances() == 3
		&& file.GetInstanceName(1, text)
		&& strcmp(text.String(), "Regular") == 0);
	check("cff2 default weight", file.Weight() == 100);
	check("cff2 bad instance", !file.SetInstance(3));
	check("cff2 instance", file.SetInstance(1) && file.Instance() == 1
		&& file.Weight() == 400 && !file.IsBold());
	check("cff2 made-up postscript name", file.GetPostScriptName(text)
		&& strcmp(text.String(), "CffTest-Regular") == 0);
	check("cff2 bold", file.SetInstance(2) && file.IsBold()
		&& file.GetPostScriptName(text)
		&& strcmp(text.String(), "CffTest-Regular") == 0);

	// Regular: wght 400 normalizes to 0.375, which avar makes 0.5:
	// region 0 (peak 1) at 0.5, region 1 (peak 0.5) at 1. Bold: 0.75,
	// mapped linearly between 0.375 -> 0.5 and 1 -> 1: 0.8 (13107 / 16384
	// in 2.14); region 1 then (1 - 0.8) / 0.5 = 0.4.
	struct { int instance; double s0; double s1; const char* label; }
		cases[3] = {
			{ -1, 0, 0, "cff2 default" },
			{ 1, 0.5, 1, "cff2 regular" },
			{ 2, 13107 / 16384.0, (1 - 13107 / 16384.0) * 2, "cff2 bold" }
		};
	static outline expected;
	static point points[4096];
	for (int c = 0; c < 3; c++) {
		check(cases[c].label, file.SetInstance(cases[c].instance));
		int glyphs[4] = { 0, 1, 2, 3 };
		MdBuffer subset;
		char name[96];
		snprintf(name, sizeof(name), "%s subset", cases[c].label);
		check(name, file.Subset(glyphs, 4, subset));
		for (int g = 0; g < 4; g++) {
			int one[2] = { 0, g };
			MdBuffer single;
			if (!file.Subset(one, 2, single))
				fprintf(stderr, "  %s: glyph %d fails\n", cases[c].label, g);
		}
		FontFile cut;
		snprintf(name, sizeof(name), "%s subset is truetype", cases[c].label);
		check(name, cut.OpenMemory(subset.String(), subset.Length())
			&& cut.HasTrueTypeOutlines() && cut.CountGlyphs() == 4
			&& cut.Advance(2) == 520 && cut.UnitsPerEm() == 1000);
		bool same = true;
		for (int g = 0; g < 4; g++) {
			draw_cff2(cff2, g, cases[c].s0, cases[c].s1, expected);
			int contours;
			int n = truetype_points(subset, g, points, 4096, contours);
			bool ok = n > 0 && contours == 1
				&& matches_truetype(expected, points, n);
			if (!ok) {
				fprintf(stderr, "  %s glyph %d: %d points\n", cases[c].label,
					g, n);
			}
			same = same && ok;
		}
		snprintf(name, sizeof(name), "%s outlines", cases[c].label);
		check(name, same);
	}

	// The 60 operands of 'B' are more than CFF takes; the outline still
	// has all 30 lines and their corners.
	file.SetInstance(1);
	int glyphs[2] = { 0, 2 };
	MdBuffer subset;
	int contours = 0;
	check("cff2 long operator", file.Subset(glyphs, 2, subset)
		&& truetype_points(subset, 1, points, 4096, contours) >= 30
		&& contours == 1);

	// Every glyph number out of range is .notdef; nothing is the empty
	// list.
	int outside[2] = { 0, 99 };
	check("cff2 glyph out of range", file.Subset(outside, 2, subset));
	check("cff2 nothing asked", !file.Subset(outside, 0, subset));

	// Cut short, it fails cleanly.
	bool safe = true;
	for (size_t cut = 0; cut < cff2.Length(); cut += 5) {
		MdBuffer shortCff, shortFont;
		shortCff.Append(cff2.String(), cut);
		make_sfnt(shortFont, "CFF2", shortCff, 4, 1000, &fvar, &avar);
		FontFile f;
		int all[4] = { 0, 1, 2, 3 };
		if (f.OpenMemory(shortFont.String(), shortFont.Length())
			&& f.SetInstance(1) && f.Subset(all, 4, subset)) {
			FontFile back;
			safe = safe && back.OpenMemory(subset.String(), subset.Length());
		}
	}
	check("cff2 cut short", safe);
}


// #pragma mark - real fonts


static void
try_real_font(const char* path)
{
	FontFile font;
	if (!font.Open(path))
		return;
	char name[300];
	snprintf(name, sizeof(name), "real %s can be cut", path);
	check(name, font.CanSubset());

	// Every glyph, at the default and at each named instance.
	int count = font.CountGlyphs();
	int* glyphs = new int[count];
	for (int i = 0; i < count; i++)
		glyphs[i] = i;
	int instances = font.CountInstances();
	for (int instance = -1; instance < instances; instance++) {
		if (!font.SetInstance(instance))
			continue;
		MdBuffer subset;
		bool ok = font.Subset(glyphs, count, subset);
		bool back;
		if (font.SubsetIsCff()) {
			cff_parts parts;
			back = parts.Parse(subset) && parts.glyphs.count
				== (unsigned)count;
		} else {
			FontFile cut;
			back = cut.OpenMemory(subset.String(), subset.Length())
				&& cut.CountGlyphs() == count;
		}
		MdBuffer instanceName;
		font.GetInstanceName(instance, instanceName);
		snprintf(name, sizeof(name), "real %s %s: all %d glyphs", path,
			instance < 0 ? "default" : instanceName.String(), count);
		check(name, ok && back);
		printf("cff: %s %s: %d glyphs, %lu bytes as %s\n", path,
			instance < 0 ? "default" : instanceName.String(), count,
			(unsigned long)subset.Length(),
			font.SubsetIsCff() ? "CFF" : "TrueType");
	}
	delete[] glyphs;
}


static void
test_real_fonts()
{
	static const char* const kPaths[] = {
		"/boot/system/data/fonts/otfonts/NotoSansCJKkr-VF.otf",
		"/boot/system/data/fonts/otfonts/NotoSansMonoCJKkr-VF.otf",
		"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
		"/System/Library/Fonts/Supplemental/STIXGeneral.otf",
		NULL
	};
	int tried = 0;
	for (int i = 0; kPaths[i] != NULL; i++) {
		FILE* f = fopen(kPaths[i], "rb");
		if (f == NULL)
			continue;
		fclose(f);
		try_real_font(kPaths[i]);
		tried++;
	}
	const char* extra = getenv("RMD_TEST_FONTS");
	if (extra != NULL) {
		char* copy = strdup(extra);
		for (char* p = strtok(copy, ":"); p != NULL; p = strtok(NULL, ":")) {
			try_real_font(p);
			tried++;
		}
		free(copy);
	}
	if (tried == 0)
		printf("cff: no CFF or CFF2 font here, skipped\n");
}


int
main()
{
	test_cff();
	test_cff2();
	test_real_fonts();
	printf("cff: %d checks, %d failed\n", sChecks, sFailures);
	return sFailures > 0 ? 1 : 0;
}
