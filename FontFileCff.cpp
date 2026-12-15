/*
 * FontFile -- cutting CFF and CFF2 fonts down to the glyphs used. See
 * FontFile.h.
 *
 * Every glyph's charstring is first made into a plain CFF (version 1)
 * charstring: the subroutines it calls are written out in place, and
 *
 *  - from a CFF font, the operators and numbers are kept as they were;
 *  - from a CFF2 font, the blends are worked out at the instance's
 *    coordinates, coordinates are rounded to whole units along the
 *    outline (so the errors do not add up), and operators with more
 *    operands than CFF allows (48) are split. A CFF2 Private DICT loses
 *    its blends and vsindex the same way.
 *
 * What comes out:
 *
 *  - From CFF, a CID-keyed CFF with the identity charset (CID i is glyph
 *    i), its CIDs grouped by the source's Font DICTs, no subroutines.
 *  - From CFF2, a TrueType font: the outlines of a variable font overlap
 *    where strokes cross, which TrueType allows and CFF does not, and some
 *    readers (Apple's) fill overlapping CFF contours even-odd, leaving
 *    holes. The cubic curves become quadratic ones within half a unit, so
 *    the glyphs stay within some 1.5/1000 em of the instance's.
 *
 * Anything this does not know (a FontMatrix other than 1/1000 em, Type 1
 * charstrings, seac accents, the arithmetic operators) makes Subset()
 * fail, and the export then draws that font's glyphs as outlines.
 *
 * Distributed under the terms of the MIT License.
 */

#include "FontFile.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>


namespace {

static const int kMaxStack = 513;			// CFF2's; CFF has 48
static const int kMaxOutputOperands = 48;
static const int kMaxSubrDepth = 10;
static const int kMaxHints = 96;
static const size_t kMaxSubrBytes = 32 * 1024 * 1024;
static const size_t kMaxCharstring = 256 * 1024;

enum {
	kHStem = 1, kVStem = 3, kVMoveTo = 4, kRLineTo = 5, kHLineTo = 6,
	kVLineTo = 7, kRRCurveTo = 8, kCallSubr = 10, kReturn = 11,
	kEscape = 12, kEndChar = 14, kVSIndex = 15, kBlend = 16, kHStemHM = 18,
	kHintMask = 19, kCntrMask = 20, kRMoveTo = 21, kHMoveTo = 22,
	kVStemHM = 23, kRCurveLine = 24, kRLineCurve = 25, kVVCurveTo = 26,
	kHHCurveTo = 27, kCallGSubr = 29, kVHCurveTo = 30, kHVCurveTo = 31,

	// Two-byte operators are 0x0c00 + the second byte.
	kDotSection = 0x0c00, kHFlex = 0x0c22, kFlex = 0x0c23,
	kHFlex1 = 0x0c24, kFlex1 = 0x0c25,

	// DICT operators.
	kDictFontBBox = 5, kDictCharStrings = 17, kDictPrivate = 18,
	kDictSubrs = 19, kDictVSIndex = 22, kDictBlend = 23,
	kDictVStore = 24,
	kDictCharstringType = 0x0c06, kDictFontMatrix = 0x0c07,
	kDictSyntheticBase = 0x0c14, kDictROS = 0x0c1e,
	kDictCIDCount = 0x0c22, kDictFDArray = 0x0c24, kDictFDSelect = 0x0c25
};


static unsigned int
u16(const unsigned char* p)
{
	return (p[0] << 8) | p[1];
}


static unsigned long
u32(const unsigned char* p)
{
	return ((unsigned long)p[0] << 24) | ((unsigned long)p[1] << 16)
		| ((unsigned long)p[2] << 8) | p[3];
}


static unsigned long
read_offset(const unsigned char* p, int size)
{
	unsigned long value = 0;
	for (int i = 0; i < size; i++)
		value = (value << 8) | p[i];
	return value;
}


static void
put_offset(MdBuffer& out, unsigned long value, int size)
{
	for (int i = size - 1; i >= 0; i--)
		out.Append((char)((value >> (i * 8)) & 0xff));
}


static long
round_half_up(double value)
{
	return (long)floor(value + 0.5);
}


static bool
is_whole(double value)
{
	return fabs(value - floor(value + 0.5)) < 1e-7;
}


// A number in a charstring: an integer when it is one, else 16.16.
static bool
put_charstring_number(MdBuffer& out, double value)
{
	if (is_whole(value) && fabs(value) <= 32767) {
		long v = round_half_up(value);
		if (v >= -107 && v <= 107)
			out.Append((char)(v + 139));
		else if (v >= 108 && v <= 1131) {
			v -= 108;
			out.Append((char)((v >> 8) + 247));
			out.Append((char)(v & 0xff));
		} else if (v >= -1131 && v <= -108) {
			v = -v - 108;
			out.Append((char)((v >> 8) + 251));
			out.Append((char)(v & 0xff));
		} else {
			out.Append((char)28);
			out.Append((char)((v >> 8) & 0xff));
			out.Append((char)(v & 0xff));
		}
		return true;
	}
	if (fabs(value) >= 32768)
		return false;
	long fixed = round_half_up(value * 65536.0);
	unsigned long bits = (unsigned long)fixed & 0xffffffffUL;
	out.Append((char)255);
	put_offset(out, bits, 4);
	return true;
}


static void
put_operator(MdBuffer& out, int op)
{
	if (op >= 0x0c00) {
		out.Append((char)12);
		out.Append((char)(op & 0xff));
	} else
		out.Append((char)op);
}


// A number in a DICT: an integer, or a real written out in decimal.
static void
put_dict_number(MdBuffer& out, double value)
{
	if (is_whole(value) && fabs(value) < 2147483647.0) {
		long v = round_half_up(value);
		if (v >= -107 && v <= 107)
			out.Append((char)(v + 139));
		else if (v >= 108 && v <= 1131) {
			v -= 108;
			out.Append((char)((v >> 8) + 247));
			out.Append((char)(v & 0xff));
		} else if (v >= -1131 && v <= -108) {
			v = -v - 108;
			out.Append((char)((v >> 8) + 251));
			out.Append((char)(v & 0xff));
		} else if (v >= -32768 && v <= 32767) {
			out.Append((char)28);
			put_offset(out, (unsigned long)v & 0xffff, 2);
		} else {
			out.Append((char)29);
			put_offset(out, (unsigned long)v & 0xffffffffUL, 4);
		}
		return;
	}

	// Six decimals at most, the trailing zeros left off.
	char digits[48];
	int count = 0;
	if (value < 0) {
		digits[count++] = 0xe;
		value = -value;
	}
	double scaled = floor(value * 1000000.0 + 0.5);
	double whole = floor(scaled / 1000000.0);
	long fraction = (long)(scaled - whole * 1000000.0);
	char text[24];
	int length = 0;
	if (whole == 0)
		text[length++] = '0';
	else {
		char reversed[24];
		int n = 0;
		while (whole >= 1 && n < 20) {
			double next = floor(whole / 10);
			reversed[n++] = (char)('0' + (int)(whole - next * 10));
			whole = next;
		}
		while (n > 0)
			text[length++] = reversed[--n];
	}
	for (int i = 0; i < length && count < 40; i++)
		digits[count++] = text[i] - '0';
	if (fraction != 0) {
		digits[count++] = 0xa;
		int places = 6;
		while (fraction % 10 == 0) {
			fraction /= 10;
			places--;
		}
		char decimals[8];
		for (int i = places - 1; i >= 0; i--) {
			decimals[i] = (char)(fraction % 10);
			fraction /= 10;
		}
		for (int i = 0; i < places; i++)
			digits[count++] = decimals[i];
	}
	digits[count++] = 0xf;
	if (count % 2 != 0)
		digits[count++] = 0xf;
	out.Append((char)30);
	for (int i = 0; i < count; i += 2)
		out.Append((char)((digits[i] << 4) | digits[i + 1]));
}


// Reads a DICT operand at p; false when p is not at one.
static bool
read_dict_number(const unsigned char* p, size_t length, size_t& at,
	double& value)
{
	unsigned int b0 = p[at];
	if (b0 >= 32 && b0 <= 246) {
		value = (int)b0 - 139;
		at++;
	} else if (b0 >= 247 && b0 <= 250) {
		if (at + 2 > length)
			return false;
		value = ((int)b0 - 247) * 256 + p[at + 1] + 108;
		at += 2;
	} else if (b0 >= 251 && b0 <= 254) {
		if (at + 2 > length)
			return false;
		value = -((int)b0 - 251) * 256 - p[at + 1] - 108;
		at += 2;
	} else if (b0 == 28) {
		if (at + 3 > length)
			return false;
		int v = u16(p + at + 1);
		value = v >= 0x8000 ? v - 0x10000 : v;
		at += 3;
	} else if (b0 == 29) {
		if (at + 5 > length)
			return false;
		unsigned long v = u32(p + at + 1);
		value = v >= 0x80000000UL ? -(double)(0xffffffffUL - v) - 1 : v;
		at += 5;
	} else if (b0 == 30) {
		// A real: decimal digits in nibbles.
		double mantissa = 0;
		int scale = 0;
		bool point = false;
		bool negative = false;
		int exponent = 0;
		int exponentSign = 0;
		bool done = false;
		at++;
		while (!done) {
			if (at >= length)
				return false;
			unsigned int byte = p[at++];
			for (int half = 0; half < 2 && !done; half++) {
				unsigned int nibble = half == 0 ? byte >> 4 : byte & 0xf;
				if (nibble <= 9) {
					if (exponentSign != 0)
						exponent = exponent * 10 + nibble;
					else {
						mantissa = mantissa * 10 + nibble;
						if (point)
							scale++;
					}
				} else if (nibble == 0xa)
					point = true;
				else if (nibble == 0xb)
					exponentSign = 1;
				else if (nibble == 0xc)
					exponentSign = -1;
				else if (nibble == 0xe)
					negative = true;
				else if (nibble == 0xf)
					done = true;
				else
					return false;
				if (exponent > 400)
					return false;
			}
		}
		value = mantissa * pow(10.0, (exponentSign < 0 ? -exponent
			: exponent) - scale);
		if (negative)
			value = -value;
	} else
		return false;
	return true;
}


// Where the blends of a CFF2 font are worked out: for each of the
// variation store's data, the scalars of its regions at the instance.
struct cff_blends {
	int			count;
	int*		regionCounts;
	double**	scalars;

	cff_blends() : count(0), regionCounts(NULL), scalars(NULL) {}
	~cff_blends()
	{
		for (int i = 0; i < count; i++)
			free(scalars[i]);
		free(scalars);
		free(regionCounts);
	}

	// Applies a blend to the operand stack: n results from n * (k + 1)
	// operands, the n on top of the stack saying how many.
	bool Blend(int vsindex, double* stack, int& depth) const
	{
		if (depth < 1 || vsindex < 0 || vsindex >= count)
			return false;
		double nValue = stack[depth - 1];
		if (nValue < 0 || !is_whole(nValue))
			return false;
		int n = (int)nValue;
		int k = regionCounts[vsindex];
		const double* s = scalars[vsindex];
		int operands = n * (k + 1);
		if (depth - 1 < operands)
			return false;
		int base = depth - 1 - operands;
		for (int i = 0; i < n; i++) {
			double value = stack[base + i];
			const double* deltas = stack + base + n + i * k;
			for (int r = 0; r < k; r++)
				value += deltas[r] * s[r];
			stack[base + i] = value;
		}
		depth = base + n;
		return true;
	}
};


// A DICT entry: its operator and operands, and where it is.
struct dict_entry {
	int		op;
	int		count;
	double	values[16];
};


// Reads a DICT into entries, keeping the first 16 operands of each.
// Blends (CFF2) are worked out when blends is given, else refused.
static bool
read_dict(const unsigned char* p, size_t length, const cff_blends* blends,
	dict_entry* entries, int capacity, int& entryCount)
{
	double stack[kMaxStack];
	int depth = 0;
	int vsindex = 0;
	entryCount = 0;
	size_t at = 0;
	while (at < length) {
		unsigned int b0 = p[at];
		if (b0 >= 28 && b0 != 31 && b0 != 255) {
			if (depth >= kMaxStack || !read_dict_number(p, length, at,
					stack[depth])) {
				return false;
			}
			depth++;
			continue;
		}
		int op = b0;
		at++;
		if (b0 == 12) {
			if (at >= length)
				return false;
			op = 0x0c00 | p[at++];
		}
		if (op == kDictBlend) {
			if (blends == NULL || !blends->Blend(vsindex, stack, depth))
				return false;
			continue;
		}
		if (op == kDictVSIndex) {
			if (depth != 1)
				return false;
			vsindex = (int)stack[0];
		}
		if (entryCount < capacity) {
			dict_entry& entry = entries[entryCount++];
			entry.op = op;
			entry.count = depth;
			for (int i = 0; i < depth && i < 16; i++)
				entry.values[i] = stack[i];
		}
		depth = 0;
	}
	return depth == 0;
}


static const dict_entry*
find_entry(const dict_entry* entries, int count, int op)
{
	for (int i = 0; i < count; i++) {
		if (entries[i].op == op)
			return &entries[i];
	}
	return NULL;
}


static bool
entry_offset(const dict_entry* entry, unsigned long& offset)
{
	if (entry == NULL || entry->count < 1 || entry->values[0] < 0
		|| !is_whole(entry->values[0])) {
		return false;
	}
	offset = (unsigned long)entry->values[entry->count - 1];
	return true;
}


// Whether a FontMatrix is the usual [0.001 0 0 0.001 0 0], or with
// identity true [1 0 0 1 0 0].
static bool
is_matrix(const dict_entry* entry, bool identity)
{
	if (entry->count != 6)
		return false;
	double scale = identity ? 1.0 : 0.001;
	return fabs(entry->values[0] - scale) < 1e-9
		&& fabs(entry->values[1]) < 1e-9 && fabs(entry->values[2]) < 1e-9
		&& fabs(entry->values[3] - scale) < 1e-9
		&& fabs(entry->values[4]) < 1e-9 && fabs(entry->values[5]) < 1e-9;
}


// An INDEX read whole into memory (the subroutines).
struct cff_index {
	MdBuffer		data;
	unsigned long	count;
	int				offSize;
	size_t			offsets;

	cff_index() : count(0), offSize(1), offsets(0) {}

	bool Get(unsigned long index, const unsigned char*& p,
		size_t& length) const
	{
		if (index >= count)
			return false;
		const unsigned char* d = (const unsigned char*)data.String();
		unsigned long start = read_offset(d + offsets + index * offSize,
			offSize);
		unsigned long end = read_offset(d + offsets + (index + 1) * offSize,
			offSize);
		size_t base = offsets + (count + 1) * offSize - 1;
		if (start < 1 || end < start || base + end > data.Length())
			return false;
		p = d + base + start;
		length = end - start;
		return true;
	}

	int Bias() const
	{
		return count < 1240 ? 107 : count < 33900 ? 1131 : 32768;
	}
};


// What a used Font DICT turns into.
struct cff_fd {
	bool		loaded;
	bool		ok;
	int			newIndex;
	int			vsindex;
	cff_index	subrs;
	MdBuffer	privateDict;	// for the subset: no Subrs, no blends
};


// Turns one charstring into a CFF charstring without subroutines.
struct charstring_writer {
	const cff_index*	global;
	const cff_index*	local;
	const cff_blends*	blends;
	bool				cff2;
	int					vsindex;
	MdBuffer*			out;

	double				stack[kMaxStack];
	int					depth;
	int					stems;
	bool				ended;
	// CFF2: where the outline is, exactly and as written out.
	double				exact[2];
	long				written[2];

	bool Convert(const unsigned char* p, size_t length)
	{
		depth = 0;
		stems = 0;
		ended = false;
		exact[0] = exact[1] = 0;
		written[0] = written[1] = 0;
		int result = _Run(p, length, 0);
		if (result < 0)
			return false;
		if (!ended)
			put_operator(*out, kEndChar);
		return out->Length() <= kMaxCharstring;
	}

private:
	// 1 at endchar, 0 at the end of the data or a return, -1 on failure.
	int _Run(const unsigned char* p, size_t length, int level)
	{
		size_t at = 0;
		while (at < length) {
			unsigned int b0 = p[at];
			if (b0 >= 32 || b0 == 28 || b0 == 255) {
				double value;
				if (b0 == 28) {
					if (at + 3 > length)
						return -1;
					int v = u16(p + at + 1);
					value = v >= 0x8000 ? v - 0x10000 : v;
					at += 3;
				} else if (b0 <= 246) {
					value = (int)b0 - 139;
					at++;
				} else if (b0 <= 250) {
					if (at + 2 > length)
						return -1;
					value = ((int)b0 - 247) * 256 + p[at + 1] + 108;
					at += 2;
				} else if (b0 <= 254) {
					if (at + 2 > length)
						return -1;
					value = -((int)b0 - 251) * 256 - p[at + 1] - 108;
					at += 2;
				} else {
					if (at + 5 > length)
						return -1;
					unsigned long v = u32(p + at + 1);
					value = (v >= 0x80000000UL
						? -(double)(0xffffffffUL - v) - 1 : (double)v)
						/ 65536.0;
					at += 5;
				}
				if (depth >= kMaxStack)
					return -1;
				stack[depth++] = value;
				continue;
			}

			int op = b0;
			at++;
			if (b0 == kEscape) {
				if (at >= length)
					return -1;
				op = 0x0c00 | p[at++];
			}

			switch (op) {
				case kCallSubr:
				case kCallGSubr:
				{
					const cff_index* subrs = op == kCallSubr ? local : global;
					if (subrs == NULL || depth < 1 || level >= kMaxSubrDepth)
						return -1;
					double number = stack[--depth] + subrs->Bias();
					const unsigned char* subr;
					size_t subrLength;
					if (number < 0 || !is_whole(number)
						|| !subrs->Get((unsigned long)number, subr,
							subrLength)) {
						return -1;
					}
					int result = _Run(subr, subrLength, level + 1);
					if (result != 0)
						return result;
					break;
				}
				case kReturn:
					if (cff2)
						return -1;
					return 0;
				case kEndChar:
					if (cff2)
						return -1;
					// Four operands more are a seac accent, which a CID
					// font cannot have.
					if (depth >= 4)
						return -1;
					_Put(op);
					ended = true;
					return 1;
				case kVSIndex:
					if (!cff2 || depth != 1)
						return -1;
					vsindex = (int)stack[0];
					depth = 0;
					break;
				case kBlend:
					if (!cff2 || blends == NULL
						|| !blends->Blend(vsindex, stack, depth)) {
						return -1;
					}
					break;
				case kHStem:
				case kVStem:
				case kHStemHM:
				case kVStemHM:
					stems += depth / 2;
					if (!_Stems(op))
						return -1;
					break;
				case kHintMask:
				case kCntrMask:
				{
					// Operands before the mask are vertical stems.
					if (depth > 0) {
						stems += depth / 2;
						if (cff2 && !_Stems(kVStemHM))
							return -1;
					}
					if (stems > kMaxHints)
						return -1;
					size_t bytes = (stems + 7) / 8;
					if (at + bytes > length)
						return -1;
					_Put(op);
					out->Append((const char*)p + at, bytes);
					at += bytes;
					break;
				}
				case kRMoveTo:
				case kHMoveTo:
				case kVMoveTo:
				case kRLineTo:
				case kHLineTo:
				case kVLineTo:
				case kRRCurveTo:
				case kRCurveLine:
				case kRLineCurve:
				case kVVCurveTo:
				case kHHCurveTo:
				case kVHCurveTo:
				case kHVCurveTo:
				case kFlex:
				case kHFlex:
				case kFlex1:
				case kHFlex1:
					if (!_Path(op))
						return -1;
					break;
				case kDotSection:
					depth = 0;
					break;
				default:
					// The arithmetic and storage operators, or junk.
					return -1;
			}
		}
		return 0;
	}

	// CFF: the operator as it was, with the operands on the stack.
	bool _Put(int op)
	{
		for (int i = 0; i < depth; i++) {
			if (!put_charstring_number(*out, stack[i]))
				return false;
		}
		put_operator(*out, op);
		depth = 0;
		return true;
	}

	bool _PutValues(int op, const double* values, int count)
	{
		for (int i = 0; i < count; i++) {
			if (!put_charstring_number(*out, values[i]))
				return false;
		}
		put_operator(*out, op);
		return true;
	}

	bool _Stems(int op)
	{
		if (!cff2)
			return _Put(op);
		if (depth % 2 != 0)
			return false;
		// The edges as whole numbers from 0, then relative again; a long
		// list is split, each part starting from 0 again.
		long edges[kMaxStack];
		double position = 0;
		for (int i = 0; i < depth; i++) {
			position += stack[i];
			edges[i] = round_half_up(position);
		}
		for (int start = 0; start < depth; start += kMaxOutputOperands) {
			int end = start + kMaxOutputOperands < depth
				? start + kMaxOutputOperands : depth;
			double values[kMaxOutputOperands];
			for (int i = start; i < end; i++)
				values[i - start] = i == start ? edges[i]
					: edges[i] - edges[i - 1];
			if (!_PutValues(op, values, end - start))
				return false;
		}
		depth = 0;
		return true;
	}

	// The axis (0 x, 1 y) each operand of a path operator moves along,
	// or -1. False when the operand count does not fit the operator.
	bool _Axes(int op, int n, signed char* axes)
	{
		switch (op) {
			case kRMoveTo:
				if (n != 2)
					return false;
				break;
			case kHMoveTo:
			case kVMoveTo:
				if (n != 1)
					return false;
				axes[0] = op == kHMoveTo ? 0 : 1;
				return true;
			case kRLineTo:
				if (n < 2 || n % 2 != 0)
					return false;
				break;
			case kHLineTo:
			case kVLineTo:
				if (n < 1)
					return false;
				for (int i = 0; i < n; i++)
					axes[i] = (i + (op == kHLineTo ? 0 : 1)) % 2;
				return true;
			case kRRCurveTo:
				if (n < 6 || n % 6 != 0)
					return false;
				break;
			case kRCurveLine:
				if (n < 8 || (n - 2) % 6 != 0)
					return false;
				break;
			case kRLineCurve:
				if (n < 8 || (n - 6) % 2 != 0)
					return false;
				break;
			case kHHCurveTo:
			case kVVCurveTo:
			{
				// [d1] {da db1 db2 dc}+: hh moves along x, with an
				// optional first dy; vv the other way around.
				if (n < 4 || (n % 4 != 0 && n % 4 != 1))
					return false;
				int along = op == kHHCurveTo ? 0 : 1;
				int i = 0;
				if (n % 4 == 1)
					axes[i++] = 1 - along;
				for (; i < n; i += 4) {
					axes[i] = along;
					axes[i + 1] = 0;
					axes[i + 2] = 1;
					axes[i + 3] = along;
				}
				return true;
			}
			case kHVCurveTo:
			case kVHCurveTo:
			{
				// Curves of four operands that start out along x and y in
				// turn: x x y y, then y x y x. A last operand is along the
				// other axis of the last curve's end.
				if (n < 4 || (n % 4 != 0 && n % 4 != 1))
					return false;
				int horizontal = op == kHVCurveTo ? 1 : 0;
				int i = 0;
				for (; i + 4 <= n; i += 4) {
					if (horizontal) {
						axes[i] = 0; axes[i + 1] = 0;
						axes[i + 2] = 1; axes[i + 3] = 1;
					} else {
						axes[i] = 1; axes[i + 1] = 0;
						axes[i + 2] = 1; axes[i + 3] = 0;
					}
					horizontal = !horizontal;
				}
				if (i < n)
					axes[i] = horizontal ? 1 : 0;
				return true;
			}
			case kFlex:
				if (n != 13)
					return false;
				for (int i = 0; i < 12; i++)
					axes[i] = i % 2;
				axes[12] = -1;
				return true;
			default:
				return false;
		}
		for (int i = 0; i < n; i++)
			axes[i] = i % 2;
		return true;
	}

	bool _Path(int op)
	{
		if (!cff2)
			return _Put(op);

		// The flexes with implied coordinates become plain flexes, so
		// the rounding cannot change which coordinate is implied.
		if (op == kHFlex || op == kHFlex1 || op == kFlex1) {
			double d[13];
			const double* s = stack;
			if (op == kHFlex && depth == 7) {
				double v[13] = { s[0], 0, s[1], s[2], s[3], 0, s[4], 0,
					s[5], -s[2], s[6], 0, 50 };
				memcpy(d, v, sizeof(d));
			} else if (op == kHFlex1 && depth == 9) {
				double v[13] = { s[0], s[1], s[2], s[3], s[4], 0, s[5], 0,
					s[6], s[7], s[8], -(s[1] + s[3] + s[7]), 50 };
				memcpy(d, v, sizeof(d));
			} else if (op == kFlex1 && depth == 11) {
				double dx = 0;
				double dy = 0;
				for (int i = 0; i < 10; i += 2) {
					d[i] = s[i];
					d[i + 1] = s[i + 1];
					dx += s[i];
					dy += s[i + 1];
				}
				if (fabs(dx) > fabs(dy)) {
					d[10] = s[10];
					d[11] = -dy;
				} else {
					d[10] = -dx;
					d[11] = s[10];
				}
				d[12] = 50;
			} else
				return false;
			memcpy(stack, d, sizeof(d));
			depth = 13;
			op = kFlex;
		}

		signed char axes[kMaxStack];
		int n = depth;
		if (!_Axes(op, n, axes))
			return false;
		double values[kMaxStack];
		for (int i = 0; i < n; i++) {
			int axis = axes[i];
			if (axis < 0) {
				values[i] = stack[i];
				continue;
			}
			exact[axis] += stack[i];
			long rounded = round_half_up(exact[axis]);
			values[i] = rounded - written[axis];
			written[axis] = rounded;
		}
		depth = 0;
		if (n <= kMaxOutputOperands)
			return _PutValues(op, values, n);

		// Too many operands for CFF: in parts the operator can be
		// repeated with.
		switch (op) {
			case kRLineTo:
			case kHLineTo:
			case kVLineTo:
			case kRRCurveTo:
			{
				// 48 is a whole number of pairs and of curves.
				for (int start = 0; start < n; start += 48) {
					int count = n - start < 48 ? n - start : 48;
					if (!_PutValues(op, values + start, count))
						return false;
				}
				return true;
			}
			case kRCurveLine:
			{
				int curves = n - 2;
				for (int start = 0; start < curves; start += 48) {
					int count = curves - start < 48 ? curves - start : 48;
					if (!_PutValues(kRRCurveTo, values + start, count))
						return false;
				}
				return _PutValues(kRLineTo, values + curves, 2);
			}
			case kRLineCurve:
			{
				int lines = n - 6;
				for (int start = 0; start < lines; start += 48) {
					int count = lines - start < 48 ? lines - start : 48;
					if (!_PutValues(kRLineTo, values + start, count))
						return false;
				}
				return _PutValues(kRRCurveTo, values + lines, 6);
			}
			case kHHCurveTo:
			case kVVCurveTo:
			{
				// The odd first operand only goes with the first part.
				int start = 0;
				int first = n % 4 == 1 ? 45 : 44;
				while (start < n) {
					int step = start == 0 ? first : 44;
					int count = n - start < step ? n - start : step;
					if (!_PutValues(op, values + start, count))
						return false;
					start += count;
				}
				return true;
			}
			case kHVCurveTo:
			case kVHCurveTo:
			{
				// An even number of curves per part, so the next one
				// starts along the same axis; the odd last operand goes
				// with the last part.
				int start = 0;
				while (n - start > kMaxOutputOperands) {
					if (!_PutValues(op, values + start, 40))
						return false;
					start += 40;
				}
				return _PutValues(op, values + start, n - start);
			}
			default:
				return false;
		}
	}
};



// #pragma mark - TrueType outlines


// A glyph's outline as TrueType points: the cubic curves of a charstring
// become quadratic ones, each cut into as many pieces as it takes to stay
// within kTolerance of the curve.
static const double kTolerance = 0.5;

struct tt_point {
	long	x;
	long	y;
	bool	on;
};

struct glyph_builder {
	tt_point*	points;
	int			count;
	int			capacity;
	int*		ends;
	int			contours;
	int			endCapacity;
	int			start;		// of the open contour, or -1
	long		x;
	long		y;
	bool		failed;

	glyph_builder()
		:
		points(NULL), count(0), capacity(0), ends(NULL), contours(0),
		endCapacity(0), start(-1), x(0), y(0), failed(false)
	{
	}

	~glyph_builder()
	{
		free(points);
		free(ends);
	}

	void Reset()
	{
		count = 0;
		contours = 0;
		start = -1;
		x = y = 0;
		failed = false;
	}

	void _Add(double px, double py, bool on)
	{
		if (count >= capacity) {
			int grown = capacity > 0 ? capacity * 2 : 64;
			tt_point* more = (tt_point*)realloc(points,
				grown * sizeof(tt_point));
			if (more == NULL || grown > 0xfff0) {
				failed = true;
				return;
			}
			points = more;
			capacity = grown;
		}
		tt_point& point = points[count];
		point.x = round_half_up(px);
		point.y = round_half_up(py);
		point.on = on;
		// Two on-curve points in the same place are one.
		if (on && count > start && start >= 0 && points[count - 1].on
			&& points[count - 1].x == point.x
			&& points[count - 1].y == point.y) {
			return;
		}
		count++;
	}

	void MoveTo(long nx, long ny)
	{
		Close();
		x = nx;
		y = ny;
		start = count;
		_Add(x, y, true);
	}

	void LineTo(long nx, long ny)
	{
		if (start < 0)
			MoveTo(x, y);
		x = nx;
		y = ny;
		_Add(x, y, true);
	}

	void CurveTo(long x1, long y1, long x2, long y2, long x3, long y3)
	{
		if (start < 0)
			MoveTo(x, y);
		double p0[2] = { (double)x, (double)y };
		double p1[2] = { (double)x1, (double)y1 };
		double p2[2] = { (double)x2, (double)y2 };
		double p3[2] = { (double)x3, (double)y3 };

		// A quadratic with the control point (3 (p1 + p2) - (p0 + p3)) / 4
		// is off the cubic by at most sqrt(3) / 36 |p3 - 3 p2 + 3 p1 - p0|;
		// in n pieces that difference is n^3 times smaller.
		double dx = p3[0] - 3 * p2[0] + 3 * p1[0] - p0[0];
		double dy = p3[1] - 3 * p2[1] + 3 * p1[1] - p0[1];
		double error = sqrt(3.0) / 36 * sqrt(dx * dx + dy * dy);
		int pieces = 1;
		while (pieces < 32 && error / ((double)pieces * pieces * pieces)
				> kTolerance) {
			pieces++;
		}

		for (int i = 0; i < pieces; i++) {
			double t0 = (double)i / pieces;
			double t1 = (double)(i + 1) / pieces;
			double q[4][2];
			_Piece(p0, p1, p2, p3, t0, t1, q);
			double cx = (3 * (q[1][0] + q[2][0]) - (q[0][0] + q[3][0])) / 4;
			double cy = (3 * (q[1][1] + q[2][1]) - (q[0][1] + q[3][1])) / 4;
			_Add(cx, cy, false);
			if (i + 1 < pieces)
				_Add(q[3][0], q[3][1], true);
		}
		x = x3;
		y = y3;
		_Add(x, y, true);
	}

	// The part of a cubic between t0 and t1, as a cubic.
	static void _Piece(const double* p0, const double* p1, const double* p2,
		const double* p3, double t0, double t1, double q[4][2])
	{
		for (int axis = 0; axis < 2; axis++) {
			double a = p0[axis];
			double b = p1[axis];
			double c = p2[axis];
			double d = p3[axis];
			// The curve and its derivative at t.
			double t[2] = { t0, t1 };
			double value[2], slope[2];
			for (int k = 0; k < 2; k++) {
				double u = t[k];
				double v = 1 - u;
				value[k] = v * v * v * a + 3 * v * v * u * b
					+ 3 * v * u * u * c + u * u * u * d;
				slope[k] = 3 * (v * v * (b - a) + 2 * v * u * (c - b)
					+ u * u * (d - c));
			}
			double h = (t1 - t0) / 3;
			q[0][axis] = value[0];
			q[1][axis] = value[0] + slope[0] * h;
			q[2][axis] = value[1] - slope[1] * h;
			q[3][axis] = value[1];
		}
	}

	void Close()
	{
		if (start < 0)
			return;
		// The end at the start is implied.
		if (count - start > 1 && points[count - 1].on
			&& points[count - 1].x == points[start].x
			&& points[count - 1].y == points[start].y) {
			count--;
		}
		if (count - start < 2)
			count = start;
		else {
			if (contours >= endCapacity) {
				int grown = endCapacity > 0 ? endCapacity * 2 : 16;
				int* more = (int*)realloc(ends, grown * sizeof(int));
				if (more == NULL) {
					failed = true;
					start = -1;
					return;
				}
				ends = more;
				endCapacity = grown;
			}
			ends[contours++] = count - 1;
		}
		start = -1;
	}

	// The glyph's 'glyf' data, nothing for a blank one. TrueType wants
	// outer contours clockwise, CFF has them counter-clockwise: each
	// contour is turned around, keeping its first point first.
	bool Encode(MdBuffer& out, int* bounds)
	{
		Close();
		bounds[0] = bounds[1] = bounds[2] = bounds[3] = 0;
		if (failed || contours > 0x7fff)
			return false;
		if (contours == 0)
			return true;

		tt_point* turned = (tt_point*)malloc(count * sizeof(tt_point));
		if (turned == NULL)
			return false;
		int first = 0;
		for (int c = 0; c < contours; c++) {
			int last = ends[c];
			turned[first] = points[first];
			for (int i = first + 1; i <= last; i++)
				turned[i] = points[last - (i - first - 1)];
			first = last + 1;
		}

		long box[4] = { turned[0].x, turned[0].y, turned[0].x, turned[0].y };
		for (int i = 1; i < count; i++) {
			if (turned[i].x < box[0]) box[0] = turned[i].x;
			if (turned[i].y < box[1]) box[1] = turned[i].y;
			if (turned[i].x > box[2]) box[2] = turned[i].x;
			if (turned[i].y > box[3]) box[3] = turned[i].y;
		}
		for (int i = 0; i < 4; i++) {
			if (box[i] < -32768 || box[i] > 32767) {
				free(turned);
				return false;
			}
			bounds[i] = (int)box[i];
		}

		put_offset(out, contours, 2);
		for (int i = 0; i < 4; i++)
			put_offset(out, (unsigned long)box[i] & 0xffff, 2);
		for (int c = 0; c < contours; c++)
			put_offset(out, ends[c], 2);
		put_offset(out, 0, 2);		// no instructions

		// Flags, then the x and y deltas: a byte with its sign in the
		// flag when it fits, nothing when it is 0.
		MdBuffer xs, ys;
		long previousX = 0;
		long previousY = 0;
		for (int i = 0; i < count; i++) {
			long dx = turned[i].x - previousX;
			long dy = turned[i].y - previousY;
			previousX = turned[i].x;
			previousY = turned[i].y;
			unsigned int flag = turned[i].on ? 0x01 : 0;
			if (dx == 0)
				flag |= 0x10;
			else if (dx >= -255 && dx <= 255) {
				flag |= 0x02 | (dx > 0 ? 0x10 : 0);
				xs.Append((char)(dx > 0 ? dx : -dx));
			} else
				put_offset(xs, (unsigned long)dx & 0xffff, 2);
			if (dy == 0)
				flag |= 0x20;
			else if (dy >= -255 && dy <= 255) {
				flag |= 0x04 | (dy > 0 ? 0x20 : 0);
				ys.Append((char)(dy > 0 ? dy : -dy));
			} else
				put_offset(ys, (unsigned long)dy & 0xffff, 2);
			out.Append((char)flag);
		}
		out.Append(xs.String(), xs.Length());
		out.Append(ys.String(), ys.Length());
		free(turned);
		return true;
	}
};


// Draws a charstring without subroutines or blends (as charstring_writer
// makes them) into a glyph_builder.
static bool
draw_charstring(const unsigned char* p, size_t length, glyph_builder& glyph)
{
	double stack[kMaxStack];
	int depth = 0;
	int stems = 0;
	bool widthDone = false;
	long x = 0;
	long y = 0;
	size_t at = 0;
	glyph.Reset();
	while (at < length) {
		unsigned int b0 = p[at];
		if (b0 >= 32 || b0 == 28 || b0 == 255) {
			double value;
			if (b0 == 28) {
				if (at + 3 > length)
					return false;
				int v = u16(p + at + 1);
				value = v >= 0x8000 ? v - 0x10000 : v;
				at += 3;
			} else if (b0 <= 246) {
				value = (int)b0 - 139;
				at++;
			} else if (b0 <= 250) {
				if (at + 2 > length)
					return false;
				value = ((int)b0 - 247) * 256 + p[at + 1] + 108;
				at += 2;
			} else if (b0 <= 254) {
				if (at + 2 > length)
					return false;
				value = -((int)b0 - 251) * 256 - p[at + 1] - 108;
				at += 2;
			} else {
				if (at + 5 > length)
					return false;
				unsigned long v = u32(p + at + 1);
				value = (v >= 0x80000000UL ? -(double)(0xffffffffUL - v) - 1
					: (double)v) / 65536.0;
				at += 5;
			}
			if (depth >= kMaxStack)
				return false;
			stack[depth++] = value;
			continue;
		}
		int op = b0;
		at++;
		if (b0 == kEscape) {
			if (at >= length)
				return false;
			op = 0x0c00 | p[at++];
		}

		// The first operator that clears the stack can have the advance
		// width in front: one operand more than it takes.
		const double* s = stack;
		int n = depth;
		if (!widthDone && op != kReturn) {
			bool extra = false;
			switch (op) {
				case kHStem: case kVStem: case kHStemHM: case kVStemHM:
				case kHintMask: case kCntrMask:
					extra = n % 2 != 0;
					break;
				case kRMoveTo:
					extra = n > 2;
					break;
				case kHMoveTo: case kVMoveTo:
					extra = n > 1;
					break;
				case kEndChar:
					extra = n > 0;
					break;
			}
			widthDone = true;
			if (extra) {
				s++;
				n--;
			}
		}

		switch (op) {
			case kHStem: case kVStem: case kHStemHM: case kVStemHM:
				stems += n / 2;
				break;
			case kHintMask: case kCntrMask:
			{
				stems += n / 2;
				size_t bytes = (stems + 7) / 8;
				if (at + bytes > length)
					return false;
				at += bytes;
				break;
			}
			case kRMoveTo:
				if (n != 2)
					return false;
				x += (long)s[0];
				y += (long)s[1];
				glyph.MoveTo(x, y);
				break;
			case kHMoveTo:
			case kVMoveTo:
				if (n != 1)
					return false;
				if (op == kHMoveTo)
					x += (long)s[0];
				else
					y += (long)s[0];
				glyph.MoveTo(x, y);
				break;
			case kRLineTo:
				if (n < 2 || n % 2 != 0)
					return false;
				for (int i = 0; i < n; i += 2) {
					x += (long)s[i];
					y += (long)s[i + 1];
					glyph.LineTo(x, y);
				}
				break;
			case kHLineTo:
			case kVLineTo:
			{
				if (n < 1)
					return false;
				bool horizontal = op == kHLineTo;
				for (int i = 0; i < n; i++) {
					if (horizontal)
						x += (long)s[i];
					else
						y += (long)s[i];
					horizontal = !horizontal;
					glyph.LineTo(x, y);
				}
				break;
			}
			case kRRCurveTo:
			case kRCurveLine:
			case kRLineCurve:
			{
				int lines = 0;
				int curves = 0;
				if (op == kRRCurveTo && n >= 6 && n % 6 == 0)
					curves = n / 6;
				else if (op == kRCurveLine && n >= 8 && (n - 2) % 6 == 0) {
					curves = (n - 2) / 6;
					lines = 1;
				} else if (op == kRLineCurve && n >= 8 && (n - 6) % 2 == 0) {
					lines = (n - 6) / 2;
					curves = 1;
				} else
					return false;
				int i = 0;
				if (op == kRLineCurve) {
					for (int k = 0; k < lines; k++, i += 2) {
						x += (long)s[i];
						y += (long)s[i + 1];
						glyph.LineTo(x, y);
					}
				}
				for (int k = 0; k < curves; k++, i += 6) {
					long x1 = x + (long)s[i];
					long y1 = y + (long)s[i + 1];
					long x2 = x1 + (long)s[i + 2];
					long y2 = y1 + (long)s[i + 3];
					x = x2 + (long)s[i + 4];
					y = y2 + (long)s[i + 5];
					glyph.CurveTo(x1, y1, x2, y2, x, y);
				}
				if (op == kRCurveLine) {
					x += (long)s[i];
					y += (long)s[i + 1];
					glyph.LineTo(x, y);
				}
				break;
			}
			case kHHCurveTo:
			case kVVCurveTo:
			{
				if (n < 4 || (n % 4 != 0 && n % 4 != 1))
					return false;
				int i = 0;
				double first = 0;
				if (n % 4 == 1)
					first = s[i++];
				for (; i < n; i += 4) {
					long x1, y1, x2, y2;
					if (op == kHHCurveTo) {
						x1 = x + (long)s[i];
						y1 = y + (long)first;
						x2 = x1 + (long)s[i + 1];
						y2 = y1 + (long)s[i + 2];
						x = x2 + (long)s[i + 3];
						y = y2;
					} else {
						x1 = x + (long)first;
						y1 = y + (long)s[i];
						x2 = x1 + (long)s[i + 1];
						y2 = y1 + (long)s[i + 2];
						x = x2;
						y = y2 + (long)s[i + 3];
					}
					first = 0;
					glyph.CurveTo(x1, y1, x2, y2, x, y);
				}
				break;
			}
			case kHVCurveTo:
			case kVHCurveTo:
			{
				if (n < 4 || (n % 4 != 0 && n % 4 != 1))
					return false;
				bool horizontal = op == kHVCurveTo;
				for (int i = 0; i + 4 <= n; i += 4) {
					long last = i + 5 == n ? (long)s[i + 4] : 0;
					long x1, y1, x2, y2;
					if (horizontal) {
						x1 = x + (long)s[i];
						y1 = y;
						x2 = x1 + (long)s[i + 1];
						y2 = y1 + (long)s[i + 2];
						y = y2 + (long)s[i + 3];
						x = x2 + last;
					} else {
						x1 = x;
						y1 = y + (long)s[i];
						x2 = x1 + (long)s[i + 1];
						y2 = y1 + (long)s[i + 2];
						x = x2 + (long)s[i + 3];
						y = y2 + last;
					}
					horizontal = !horizontal;
					glyph.CurveTo(x1, y1, x2, y2, x, y);
				}
				break;
			}
			case kFlex:
			case kHFlex:
			case kHFlex1:
			case kFlex1:
			{
				// Two curves, six points of them.
				double d[12];
				long startY = y;
				long startX = x;
				if (op == kFlex && n == 13)
					memcpy(d, s, sizeof(d));
				else if (op == kHFlex && n == 7) {
					double v[12] = { s[0], 0, s[1], s[2], s[3], 0, s[4], 0,
						s[5], -s[2], s[6], 0 };
					memcpy(d, v, sizeof(d));
				} else if (op == kHFlex1 && n == 9) {
					double v[12] = { s[0], s[1], s[2], s[3], s[4], 0, s[5],
						0, s[6], s[7], s[8], -(s[1] + s[3] + s[7]) };
					memcpy(d, v, sizeof(d));
				} else if (op == kFlex1 && n == 11) {
					double dx = 0;
					double dy = 0;
					for (int i = 0; i < 10; i++) {
						d[i] = s[i];
						if (i % 2 == 0)
							dx += s[i];
						else
							dy += s[i];
					}
					if (fabs(dx) > fabs(dy)) {
						d[10] = s[10];
						d[11] = -dy;
					} else {
						d[10] = -dx;
						d[11] = s[10];
					}
				} else
					return false;
				long px[6], py[6];
				long cx = x;
				long cy = y;
				for (int k = 0; k < 6; k++) {
					cx += (long)d[k * 2];
					cy += (long)d[k * 2 + 1];
					px[k] = cx;
					py[k] = cy;
				}
				if (op == kHFlex || op == kHFlex1)
					py[5] = startY;
				(void)startX;
				glyph.CurveTo(px[0], py[0], px[1], py[1], px[2], py[2]);
				glyph.CurveTo(px[3], py[3], px[4], py[4], px[5], py[5]);
				x = px[5];
				y = py[5];
				break;
			}
			case kEndChar:
				glyph.Close();
				return !glyph.failed;
			case kDotSection:
				break;
			default:
				return false;
		}
		depth = 0;
	}
	glyph.Close();
	return !glyph.failed;
}

}	// namespace


// Reads the parts of a 'CFF ' or 'CFF2' table the subset needs. All
// offsets are from the start of the table.
struct cff_reader {
	FontFile&		file;
	unsigned long	table;
	unsigned long	tableLength;
	bool			cff2;

	bool			cid;
	unsigned long	glyphCount;
	unsigned long	charStrings;
	int				charStringsOffSize;
	unsigned long	charStringsData;	// offsets are from one before
	unsigned long	fdSelect;			// 0: none
	int				fdCount;
	unsigned long*	fdPrivate;			// size, offset pairs
	cff_index		global;
	cff_blends		blends;

	cff_reader(FontFile& font)
		:
		file(font),
		table(0),
		tableLength(0),
		cff2(false),
		cid(false),
		glyphCount(0),
		charStrings(0),
		charStringsOffSize(1),
		charStringsData(0),
		fdSelect(0),
		fdCount(0),
		fdPrivate(NULL)
	{
	}

	~cff_reader()
	{
		free(fdPrivate);
	}

	bool Read(unsigned long offset, void* buffer, size_t length)
	{
		if (offset > tableLength || length > tableLength - offset)
			return false;
		return file._Read(table + offset, buffer, length);
	}

	bool ReadBuffer(unsigned long offset, size_t length, MdBuffer& out)
	{
		out.Clear();
		if (length == 0)
			return true;
		if (offset > tableLength || length > tableLength - offset)
			return false;
		char* data = (char*)malloc(length);
		if (data == NULL)
			return false;
		bool ok = Read(offset, data, length);
		if (ok)
			out.Append(data, length);
		free(data);
		return ok;
	}

	// An INDEX's count and offset size, where its offsets start, and
	// where it ends.
	bool IndexHeader(unsigned long offset, unsigned long& count,
		int& offSize, unsigned long& offsets, unsigned long& end)
	{
		unsigned char header[5];
		int countSize = cff2 ? 4 : 2;
		if (!Read(offset, header, countSize))
			return false;
		count = cff2 ? u32(header) : u16(header);
		if (count == 0) {
			offSize = 1;
			offsets = offset + countSize;
			end = offsets;
			return true;
		}
		if (!Read(offset + countSize, header + countSize, 1))
			return false;
		offSize = header[countSize];
		if (offSize < 1 || offSize > 4 || count > 0x1000000UL)
			return false;
		offsets = offset + countSize + 1;
		unsigned char last[4];
		if (!Read(offsets + count * offSize, last, offSize))
			return false;
		unsigned long dataEnd = read_offset(last, offSize);
		end = offsets + (count + 1) * offSize - 1 + dataEnd;
		return end <= tableLength;
	}

	bool IndexItem(unsigned long offsets, int offSize, unsigned long count,
		unsigned long index, MdBuffer& out)
	{
		unsigned char pair[8];
		if (index >= count || !Read(offsets + index * offSize, pair,
				offSize * 2)) {
			return false;
		}
		unsigned long start = read_offset(pair, offSize);
		unsigned long end = read_offset(pair + offSize, offSize);
		if (start < 1 || end < start)
			return false;
		unsigned long base = offsets + (count + 1) * offSize - 1;
		return ReadBuffer(base + start, end - start, out);
	}

	bool LoadIndex(unsigned long offset, cff_index& index)
	{
		unsigned long count, offsets, end;
		int offSize;
		if (!IndexHeader(offset, count, offSize, offsets, end)
			|| end - offset > kMaxSubrBytes
			|| !ReadBuffer(offset, end - offset, index.data)) {
			return false;
		}
		index.count = count;
		index.offSize = offSize;
		index.offsets = offsets - offset;
		return true;
	}

	bool Open(const double* coordinates, int axisCount)
	{
		const FontFile::table* item = file._Find("CFF2");
		cff2 = item != NULL;
		if (item == NULL)
			item = file._Find("CFF ");
		if (item == NULL)
			return false;
		table = item->offset;
		tableLength = item->length;

		unsigned char header[5];
		if (!Read(0, header, 5) || header[0] != (cff2 ? 2 : 1))
			return false;

		dict_entry* top = (dict_entry*)malloc(64 * sizeof(dict_entry));
		if (top == NULL)
			return false;
		int topCount = 0;
		bool ok = _ReadTop(header, top, topCount, coordinates, axisCount);
		ok = ok && _Check(top, topCount);
		free(top);
		return ok;
	}

	int FontDictFor(unsigned long glyph)
	{
		if (fdSelect == 0)
			return 0;
		unsigned char format;
		if (!Read(fdSelect, &format, 1))
			return -1;
		if (format == 0) {
			unsigned char fd;
			return Read(fdSelect + 1 + glyph, &fd, 1) ? fd : -1;
		}
		bool wide = format == 4;
		if (format != 3 && !wide)
			return -1;
		unsigned char count[4];
		if (!Read(fdSelect + 1, count, wide ? 4 : 2))
			return -1;
		unsigned long ranges = wide ? u32(count) : u16(count);
		int size = wide ? 6 : 3;
		unsigned long first = fdSelect + 1 + (wide ? 4 : 2);
		// Binary search over the ranges' first glyphs.
		unsigned long low = 0;
		unsigned long high = ranges;
		while (low < high) {
			unsigned long middle = (low + high) / 2;
			unsigned char r[10];
			if (!Read(first + middle * size, r, size + (wide ? 4 : 2)))
				return -1;
			unsigned long start = wide ? u32(r) : u16(r);
			unsigned long next = wide ? u32(r + 6) : u16(r + 3);
			if (glyph < start)
				high = middle;
			else if (glyph >= next)
				low = middle + 1;
			else
				return wide ? (int)u16(r + 4) : r[2];
		}
		return -1;
	}

	bool CharString(unsigned long glyph, MdBuffer& out)
	{
		return IndexItem(charStrings, charStringsOffSize, glyphCount, glyph,
			out);
	}

	// A Font DICT's Private DICT for the subset, and its subroutines.
	bool LoadFontDict(int index, cff_fd& fd)
	{
		fd.loaded = true;
		fd.ok = false;
		fd.vsindex = 0;
		unsigned long size = fdPrivate[index * 2];
		unsigned long offset = fdPrivate[index * 2 + 1];
		MdBuffer data;
		if (size > 65536 || !ReadBuffer(offset, size, data))
			return false;
		const unsigned char* p = (const unsigned char*)data.String();

		// Copied an entry at a time, as it was unless a blend had to be
		// worked out; Subrs and vsindex are left out.
		double stack[kMaxStack];
		int depth = 0;
		bool blended = false;
		size_t entryStart = 0;
		size_t at = 0;
		unsigned long subrs = 0;
		while (at < size) {
			unsigned int b0 = p[at];
			if (b0 >= 28 && b0 != 31 && b0 != 255) {
				if (depth >= kMaxStack
					|| !read_dict_number(p, size, at, stack[depth])) {
					return false;
				}
				depth++;
				continue;
			}
			int op = b0;
			at++;
			if (b0 == 12) {
				if (at >= size)
					return false;
				op = 0x0c00 | p[at++];
			}
			if (op == kDictBlend) {
				if (!cff2 || !blends.Blend(fd.vsindex, stack, depth))
					return false;
				blended = true;
				continue;
			}
			if (op == kDictSubrs) {
				if (depth != 1 || stack[0] < 0)
					return false;
				subrs = (unsigned long)stack[0];
			} else if (op == kDictVSIndex) {
				if (!cff2 || depth != 1)
					return false;
				fd.vsindex = (int)stack[0];
			} else if (blended) {
				for (int i = 0; i < depth; i++)
					put_dict_number(fd.privateDict, stack[i]);
				put_operator(fd.privateDict, op);
			} else {
				fd.privateDict.Append((const char*)p + entryStart,
					at - entryStart);
			}
			depth = 0;
			blended = false;
			entryStart = at;
		}
		if (depth != 0)
			return false;
		if (subrs != 0 && !LoadIndex(offset + subrs, fd.subrs))
			return false;
		fd.ok = true;
		return true;
	}

private:
	bool _ReadTop(const unsigned char* header, dict_entry* top,
		int& topCount, const double* coordinates, int axisCount)
	{
		unsigned long globalOffset;
		MdBuffer topData;
		if (cff2) {
			// Header, the Top DICT, then the global subroutines.
			unsigned int headerSize = header[2];
			unsigned int topLength = u16(header + 3);
			if (!ReadBuffer(headerSize, topLength, topData))
				return false;
			globalOffset = headerSize + topLength;
		} else {
			// Header, Name INDEX, Top DICT INDEX, String INDEX, global
			// subroutines.
			unsigned long count, offsets, end;
			int offSize;
			if (!IndexHeader(header[2], count, offSize, offsets, end))
				return false;
			unsigned long topIndex = end;
			if (!IndexHeader(topIndex, count, offSize, offsets, end)
				|| count < 1
				|| !IndexItem(offsets, offSize, count, 0, topData)) {
				return false;
			}
			if (!IndexHeader(end, count, offSize, offsets, end))
				return false;
			globalOffset = end;
		}
		if (!LoadIndex(globalOffset, global))
			return false;

		if (!read_dict((const unsigned char*)topData.String(),
				topData.Length(), NULL, top, 64, topCount)) {
			return false;
		}

		if (cff2) {
			const dict_entry* vstore = find_entry(top, topCount,
				kDictVStore);
			unsigned long offset;
			if (vstore != NULL && (!entry_offset(vstore, offset)
					|| !_ReadBlends(offset, coordinates, axisCount))) {
				return false;
			}
		}
		return true;
	}

	// The variation store: for each of its data, the region scalars at
	// the coordinates.
	bool _ReadBlends(unsigned long offset, const double* coordinates,
		int axisCount)
	{
		unsigned char lengthBytes[2];
		if (!Read(offset, lengthBytes, 2))
			return false;
		MdBuffer data;
		if (!ReadBuffer(offset + 2, u16(lengthBytes), data)
			|| data.Length() < 8) {
			return false;
		}
		const unsigned char* p = (const unsigned char*)data.String();
		size_t length = data.Length();
		if (u16(p) != 1)
			return false;
		unsigned long regionList = u32(p + 2);
		unsigned int dataCount = u16(p + 6);
		if (8 + dataCount * 4 > length || regionList + 4 > length)
			return false;
		unsigned int axes = u16(p + regionList);
		unsigned int regionCount = u16(p + regionList + 2);
		if (regionList + 4 + (unsigned long)regionCount * axes * 6 > length)
			return false;
		if (axes != (unsigned int)axisCount && axisCount > 0)
			return false;

		double* regionScalars = (double*)malloc((regionCount + 1)
			* sizeof(double));
		if (regionScalars == NULL)
			return false;
		for (unsigned int r = 0; r < regionCount; r++) {
			const unsigned char* region = p + regionList + 4 + r * axes * 6;
			double scalar = 1;
			for (unsigned int a = 0; a < axes && scalar != 0; a++) {
				double start = (short)u16(region + a * 6) / 16384.0;
				double peak = (short)u16(region + a * 6 + 2) / 16384.0;
				double end = (short)u16(region + a * 6 + 4) / 16384.0;
				double v = axisCount > 0 ? coordinates[a] : 0;
				if (peak == 0 || start > peak || peak > end
					|| (start < 0 && end > 0) || v == peak) {
					continue;
				}
				if (v <= start || v >= end)
					scalar = 0;
				else if (v < peak)
					scalar *= (v - start) / (peak - start);
				else
					scalar *= (end - v) / (end - peak);
			}
			regionScalars[r] = scalar;
		}

		blends.count = 0;
		blends.regionCounts = (int*)calloc(dataCount + 1, sizeof(int));
		blends.scalars = (double**)calloc(dataCount + 1, sizeof(double*));
		bool ok = blends.regionCounts != NULL && blends.scalars != NULL;
		for (unsigned int i = 0; i < dataCount && ok; i++) {
			unsigned long at = u32(p + 8 + i * 4);
			if (at + 6 > length) {
				ok = false;
				break;
			}
			unsigned int k = u16(p + at + 4);
			if (at + 6 + k * 2 > length) {
				ok = false;
				break;
			}
			blends.scalars[i] = (double*)malloc((k + 1) * sizeof(double));
			if (blends.scalars[i] == NULL) {
				ok = false;
				break;
			}
			blends.count = i + 1;
			blends.regionCounts[i] = k;
			for (unsigned int r = 0; r < k; r++) {
				unsigned int region = u16(p + at + 6 + r * 2);
				if (region >= regionCount) {
					ok = false;
					break;
				}
				blends.scalars[i][r] = regionScalars[region];
			}
		}
		free(regionScalars);
		return ok;
	}

	bool _Check(const dict_entry* top, int topCount)
	{
		unsigned long offset;
		const dict_entry* charStringsEntry = find_entry(top, topCount,
			kDictCharStrings);
		if (!entry_offset(charStringsEntry, offset))
			return false;
		unsigned long end;
		if (!IndexHeader(offset, glyphCount, charStringsOffSize, charStrings,
				end) || glyphCount == 0) {
			return false;
		}

		const dict_entry* type = find_entry(top, topCount,
			kDictCharstringType);
		if (type != NULL && (type->count != 1 || type->values[0] != 2))
			return false;
		if (find_entry(top, topCount, kDictSyntheticBase) != NULL)
			return false;

		// 1/1000 em, however the matrices say so.
		const dict_entry* matrix = find_entry(top, topCount,
			kDictFontMatrix);
		if (matrix != NULL && !is_matrix(matrix, false))
			return false;
		bool topMatrix = matrix != NULL;

		cid = cff2 || find_entry(top, topCount, kDictROS) != NULL;
		if (!cid) {
			const dict_entry* priv = find_entry(top, topCount, kDictPrivate);
			if (priv == NULL || priv->count != 2)
				return false;
			fdCount = 1;
			fdPrivate = (unsigned long*)malloc(2 * sizeof(unsigned long));
			if (fdPrivate == NULL)
				return false;
			fdPrivate[0] = (unsigned long)priv->values[0];
			fdPrivate[1] = (unsigned long)priv->values[1];
			return true;
		}

		const dict_entry* select = find_entry(top, topCount, kDictFDSelect);
		const dict_entry* array = find_entry(top, topCount, kDictFDArray);
		if (!entry_offset(array, offset))
			return false;
		if (select != NULL && !entry_offset(select, fdSelect))
			return false;
		unsigned long count, offsets;
		int offSize;
		if (!IndexHeader(offset, count, offSize, offsets, end) || count < 1
			|| count > 4096 || (count > 1 && fdSelect == 0)) {
			return false;
		}
		fdCount = count;
		fdPrivate = (unsigned long*)malloc(2 * count * sizeof(unsigned long));
		dict_entry* entries = (dict_entry*)malloc(32 * sizeof(dict_entry));
		bool ok = fdPrivate != NULL && entries != NULL;
		for (unsigned long i = 0; i < count && ok; i++) {
			MdBuffer data;
			int entryCount;
			ok = IndexItem(offsets, offSize, count, i, data)
				&& read_dict((const unsigned char*)data.String(),
					data.Length(), NULL, entries, 32, entryCount);
			if (!ok)
				break;
			const dict_entry* priv = find_entry(entries, entryCount,
				kDictPrivate);
			const dict_entry* fdMatrix = find_entry(entries, entryCount,
				kDictFontMatrix);
			if (priv == NULL || priv->count != 2
				|| (fdMatrix != NULL && (cff2
					|| !is_matrix(fdMatrix, topMatrix)))) {
				ok = false;
				break;
			}
			fdPrivate[i * 2] = (unsigned long)priv->values[0];
			fdPrivate[i * 2 + 1] = (unsigned long)priv->values[1];
		}
		free(entries);
		return ok;
	}
};


namespace {

static void
put_index(MdBuffer& out, const MdBuffer& data, const size_t* ends,
	unsigned long count)
{
	put_offset(out, count, 2);
	if (count == 0)
		return;
	unsigned long last = data.Length() + 1;
	int offSize = last < 0x100 ? 1 : last < 0x10000 ? 2
		: last < 0x1000000 ? 3 : 4;
	out.Append((char)offSize);
	put_offset(out, 1, offSize);
	for (unsigned long i = 0; i < count; i++)
		put_offset(out, ends[i] + 1, offSize);
	out.Append(data.String(), data.Length());
}


static void
put_index1(MdBuffer& out, const char* data, size_t length)
{
	MdBuffer item;
	item.Append(data, length);
	size_t end = length;
	put_index(out, item, &end, 1);
}


// An offset in a DICT, always five bytes so the DICT's size is known
// before the offsets are.
static void
put_dict_offset(MdBuffer& out, unsigned long value)
{
	out.Append((char)29);
	put_offset(out, value, 4);
}

}	// namespace


bool
FontFile::_SubsetCff(const int* glyphs, int count, MdBuffer& out,
	bool checkOnly)
{
	out.Clear();
	if (fUnitsPerEm != 1000 && !checkOnly)
		return false;
	bool variable = HasTable("CFF2");
	if (variable)
		_LoadAxes();
	cff_reader reader(*this);
	if (fUnitsPerEm != 1000
		|| !reader.Open(fCoordinates, fAxisCount > 0 ? fAxisCount : 0)) {
		return false;
	}
	if (checkOnly)
		return true;
	if (count <= 0 || count > 0xffff)
		return false;

	cff_fd* fds = new cff_fd[reader.fdCount];
	for (int i = 0; i < reader.fdCount; i++) {
		fds[i].loaded = false;
		fds[i].ok = false;
		fds[i].newIndex = -1;
	}
	int* fdOrder = new int[reader.fdCount];
	int usedFds = 0;
	unsigned char* glyphFd = new unsigned char[count];

	MdBuffer charStrings;
	size_t* ends = new size_t[count];
	MdBuffer source;
	MdBuffer one;
	bool ok = true;

	// From CFF2, TrueType: the glyphs, their advances and left side
	// bearings, and what maxp and head want to know.
	bool trueType = reader.cff2;
	glyph_builder outline;
	MdBuffer glyf, loca, hmtx;
	int maxPoints = 0;
	int maxContours = 0;
	int box[4] = { 0, 0, 0, 0 };
	bool anyBox = false;
	for (int i = 0; i < count && ok; i++) {
		unsigned long glyph = glyphs[i] >= 0
			&& (unsigned long)glyphs[i] < reader.glyphCount ? glyphs[i] : 0;
		int fd = reader.FontDictFor(glyph);
		if (fd < 0 || fd >= reader.fdCount) {
			ok = false;
			break;
		}
		if (!fds[fd].loaded) {
			reader.LoadFontDict(fd, fds[fd]);
			if (fds[fd].ok && usedFds < 256) {
				fds[fd].newIndex = usedFds;
				fdOrder[usedFds++] = fd;
			} else
				fds[fd].ok = false;
		}
		if (!fds[fd].ok || !reader.CharString(glyph, source)) {
			ok = false;
			break;
		}
		glyphFd[i] = (unsigned char)fds[fd].newIndex;

		charstring_writer writer;
		writer.global = &reader.global;
		writer.local = &fds[fd].subrs;
		writer.blends = &reader.blends;
		writer.cff2 = reader.cff2;
		writer.vsindex = fds[fd].vsindex;
		one.Clear();
		writer.out = &one;
		if (!writer.Convert((const unsigned char*)source.String(),
				source.Length())) {
			ok = false;
			break;
		}
		if (!trueType) {
			charStrings.Append(one.String(), one.Length());
			ends[i] = charStrings.Length();
			continue;
		}

		int bounds[4];
		put_offset(loca, glyf.Length(), 4);
		if (!draw_charstring((const unsigned char*)one.String(),
				one.Length(), outline)
			|| !outline.Encode(glyf, bounds)) {
			ok = false;
			break;
		}
		while (glyf.Length() % 4 != 0)
			glyf.Append('\0');
		put_offset(hmtx, Advance(glyph), 2);
		put_offset(hmtx, (unsigned long)bounds[0] & 0xffff, 2);
		if (outline.contours > 0) {
			if (outline.count > maxPoints)
				maxPoints = outline.count;
			if (outline.contours > maxContours)
				maxContours = outline.contours;
			for (int k = 0; k < 4; k++) {
				if (!anyBox || (k < 2 ? bounds[k] < box[k]
						: bounds[k] > box[k])) {
					box[k] = bounds[k];
				}
			}
			anyBox = true;
		}
	}

	if (ok && trueType) {
		put_offset(loca, glyf.Length(), 4);
		MdBuffer head, hhea, maxp;
		if (!_ReadTable("head", head) || head.Length() < 54
			|| !_ReadTable("hhea", hhea) || hhea.Length() < 36
			|| !_LoadMetrics()) {
			ok = false;
		} else {
			unsigned char* h = (unsigned char*)head.String();
			for (int k = 0; k < 4; k++) {
				h[36 + k * 2] = (box[k] >> 8) & 0xff;
				h[37 + k * 2] = box[k] & 0xff;
			}
			unsigned char* hh = (unsigned char*)hhea.String();
			hh[34] = (count >> 8) & 0xff;
			hh[35] = count & 0xff;

			// maxp 1.0: no hinting, simple glyphs only.
			put_offset(maxp, 0x00010000UL, 4);
			put_offset(maxp, count, 2);
			put_offset(maxp, maxPoints, 2);
			put_offset(maxp, maxContours, 2);
			put_offset(maxp, 0, 2);
			put_offset(maxp, 0, 2);
			put_offset(maxp, 1, 2);		// zones
			for (int k = 0; k < 8; k++)
				put_offset(maxp, 0, 2);
			ok = _WriteTrueType(head, hhea, maxp, hmtx, loca, glyf, out);
		}
	}

	if (ok && !trueType) {
		MdBuffer name;
		GetPostScriptName(name);
		MdBuffer fontName;
		for (size_t i = 0; i < name.Length() && fontName.Length() < 63; i++) {
			char c = name.String()[i];
			if (c > ' ' && c < 127 && strchr("[](){}<>/%", c) == NULL)
				fontName.Append(c);
		}
		if (fontName.Length() == 0)
			fontName.Append("Font");

		// The parts after the Top DICT, from the start of the charset.
		MdBuffer charset;
		if (count > 1) {
			charset.Append((char)2);
			put_offset(charset, 1, 2);
			put_offset(charset, count - 2, 2);
		} else
			charset.Append((char)0);

		MdBuffer select;
		select.Append((char)3);
		size_t rangeCountAt = select.Length();
		put_offset(select, 0, 2);
		unsigned long ranges = 0;
		for (int i = 0; i < count; i++) {
			if (i == 0 || glyphFd[i] != glyphFd[i - 1]) {
				put_offset(select, i, 2);
				select.Append((char)glyphFd[i]);
				ranges++;
			}
		}
		put_offset(select, count, 2);
		unsigned char* s = (unsigned char*)select.String();
		s[rangeCountAt] = (ranges >> 8) & 0xff;
		s[rangeCountAt + 1] = ranges & 0xff;

		MdBuffer charStringIndex;
		put_index(charStringIndex, charStrings, ends, count);

		// Font DICTs are a fixed size: Private with two 5-byte offsets.
		const size_t kFontDictSize = 11;
		size_t fdArraySize;
		{
			MdBuffer probe;
			MdBuffer dicts;
			size_t* dictEnds = new size_t[usedFds];
			for (int i = 0; i < usedFds; i++) {
				for (size_t k = 0; k < kFontDictSize; k++)
					dicts.Append('\0');
				dictEnds[i] = dicts.Length();
			}
			put_index(probe, dicts, dictEnds, usedFds);
			fdArraySize = probe.Length();
			delete[] dictEnds;
		}

		// Header, Name INDEX, Top DICT INDEX, String INDEX, no global
		// subroutines.
		MdBuffer head;
		head.Append((char)1);
		head.Append((char)0);
		head.Append((char)4);
		head.Append((char)4);
		put_index1(head, fontName.String(), fontName.Length());

		MdBuffer strings;
		{
			MdBuffer data;
			data.Append("AdobeIdentity");
			size_t stringEnds[2] = { 5, 13 };
			put_index(strings, data, stringEnds, 2);
		}

		// The Top DICT once with dummy offsets for its size.
		MdBuffer top;
		for (int pass = 0; pass < 2; pass++) {
			size_t topIndexSize = 0;
			if (pass == 1) {
				MdBuffer probe;
				put_index1(probe, top.String(), top.Length());
				topIndexSize = probe.Length();
			}
			unsigned long charsetAt = head.Length() + topIndexSize
				+ strings.Length() + 2;
			unsigned long selectAt = charsetAt + charset.Length();
			unsigned long charStringsAt = selectAt + select.Length();
			unsigned long fdArrayAt = charStringsAt + charStringIndex.Length();
			top.Clear();
			put_dict_number(top, 391);
			put_dict_number(top, 392);
			put_dict_number(top, 0);
			put_operator(top, kDictROS);
			put_dict_number(top, count);
			put_operator(top, kDictCIDCount);
			for (int i = 0; i < 4; i++)
				put_dict_number(top, fBounds[i]);
			put_operator(top, kDictFontBBox);
			put_dict_offset(top, charsetAt);
			put_operator(top, 15);
			put_dict_offset(top, charStringsAt);
			put_operator(top, kDictCharStrings);
			put_dict_offset(top, fdArrayAt);
			put_operator(top, kDictFDArray);
			put_dict_offset(top, selectAt);
			put_operator(top, kDictFDSelect);
		}

		out.Append(head.String(), head.Length());
		put_index1(out, top.String(), top.Length());
		out.Append(strings.String(), strings.Length());
		put_offset(out, 0, 2);
		out.Append(charset.String(), charset.Length());
		out.Append(select.String(), select.Length());
		out.Append(charStringIndex.String(), charStringIndex.Length());

		unsigned long privateAt = out.Length() + fdArraySize;
		MdBuffer dicts;
		size_t* dictEnds = new size_t[usedFds];
		for (int i = 0; i < usedFds; i++) {
			const MdBuffer& priv = fds[fdOrder[i]].privateDict;
			put_dict_offset(dicts, priv.Length());
			put_dict_offset(dicts, privateAt);
			put_operator(dicts, kDictPrivate);
			dictEnds[i] = dicts.Length();
			privateAt += priv.Length();
		}
		put_index(out, dicts, dictEnds, usedFds);
		delete[] dictEnds;
		for (int i = 0; i < usedFds; i++) {
			const MdBuffer& priv = fds[fdOrder[i]].privateDict;
			out.Append(priv.String(), priv.Length());
		}
		if (out.Length() != privateAt)
			ok = false;
	}

	delete[] ends;
	delete[] glyphFd;
	delete[] fdOrder;
	delete[] fds;
	if (!ok)
		out.Clear();
	return ok;
}
