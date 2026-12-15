/*
 * MarkdownHtml -- see MarkdownHtml.h.
 *
 * Block structure is found the way CommonMark describes it, one container at
 * a time: a block quote or a list item collects its lines with the container
 * markers stripped and the same parser runs again on them. That keeps nesting
 * (a list in a quote in a list item) free, at the cost of looking at a nested
 * line once per level, which is nothing at the sizes this editor handles.
 *
 * Inline text is cut into tokens first; emphasis is then matched with the
 * CommonMark delimiter rules, so "***a** b*" and "snake_case_name" come out
 * as they would on GitHub.
 *
 * Distributed under the terms of the MIT License.
 */

#include "MarkdownHtml.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


// #pragma mark - MdBuffer


MdBuffer::MdBuffer()
	:
	fData(NULL),
	fLength(0),
	fCapacity(0)
{
}


MdBuffer::~MdBuffer()
{
	free(fData);
}


bool
MdBuffer::_Reserve(size_t length)
{
	if (length + 1 <= fCapacity)
		return true;

	size_t capacity = fCapacity > 0 ? fCapacity : 64;
	while (capacity < length + 1)
		capacity *= 2;

	char* data = (char*)realloc(fData, capacity);
	if (data == NULL)
		return false;

	fData = data;
	fCapacity = capacity;
	return true;
}


void
MdBuffer::Append(const char* data, size_t length)
{
	if (length == 0 || !_Reserve(fLength + length))
		return;

	memcpy(fData + fLength, data, length);
	fLength += length;
	fData[fLength] = '\0';
}


void
MdBuffer::Append(const char* string)
{
	if (string != NULL)
		Append(string, strlen(string));
}


void
MdBuffer::Append(char c)
{
	Append(&c, 1);
}


void
MdBuffer::AppendInt(long value)
{
	char number[32];
	snprintf(number, sizeof(number), "%ld", value);
	Append(number);
}


void
MdBuffer::Truncate(size_t length)
{
	if (length < fLength) {
		fLength = length;
		fData[fLength] = '\0';
	}
}


const char*
MdBuffer::String() const
{
	return fData != NULL ? fData : "";
}


char*
MdBuffer::Detach()
{
	char* data = fData;
	if (data == NULL) {
		data = (char*)malloc(1);
		if (data != NULL)
			data[0] = '\0';
	}
	fData = NULL;
	fLength = 0;
	fCapacity = 0;
	return data;
}


MdRenderer::~MdRenderer()
{
}


// #pragma mark - support


namespace {


// Strings the parser makes up (a paragraph joined from its lines, a decoded
// entity) live here until the parse is over.
class Arena {
public:
	Arena() : fChunks(NULL) {}

	~Arena()
	{
		while (fChunks != NULL) {
			Chunk* next = fChunks->next;
			free(fChunks);
			fChunks = next;
		}
	}

	char* Copy(const char* text, size_t length)
	{
		Chunk* chunk = (Chunk*)malloc(sizeof(Chunk) + length + 1);
		if (chunk == NULL)
			return NULL;
		chunk->next = fChunks;
		fChunks = chunk;

		char* data = (char*)(chunk + 1);
		memcpy(data, text, length);
		data[length] = '\0';
		return data;
	}

private:
	struct Chunk {
		Chunk*	next;
		double	align;
	};

	Chunk*	fChunks;
};


// A plain array for plain structs: grows with realloc, never runs
// constructors.
template<class T>
class Array {
public:
	Array() : fItems(NULL), fCount(0), fCapacity(0) {}
	~Array() { free(fItems); }

	bool Add(const T& item)
	{
		if (fCount == fCapacity) {
			int capacity = fCapacity > 0 ? fCapacity * 2 : 16;
			T* items = (T*)realloc(fItems, capacity * sizeof(T));
			if (items == NULL)
				return false;
			fItems = items;
			fCapacity = capacity;
		}
		fItems[fCount++] = item;
		return true;
	}

	int Count() const { return fCount; }
	void SetCount(int count) { if (count < fCount) fCount = count; }
	T& operator[](int index) { return fItems[index]; }
	const T& operator[](int index) const { return fItems[index]; }
	T* Items() { return fItems; }

private:
	Array(const Array&);
	Array& operator=(const Array&);

	T*		fItems;
	int		fCount;
	int		fCapacity;
};


struct Line {
	const char*	text;
	int			length;
};


inline Line
make_line(const char* text, int length)
{
	Line line;
	line.text = text;
	line.length = length;
	return line;
}


inline bool
is_space(char c)
{
	return c == ' ' || c == '\t';
}


inline bool
is_whitespace(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'
		|| c == '\v';
}


inline bool
is_punctuation(char c)
{
	return (unsigned char)c < 0x80 && ispunct((unsigned char)c);
}


inline bool
is_non_ascii(char c)
{
	return (unsigned char)c >= 0x80;
}


int
leading_spaces(const Line& line)
{
	int count = 0;
	while (count < line.length && line.text[count] == ' ')
		count++;
	return count;
}


bool
is_blank(const Line& line)
{
	for (int i = 0; i < line.length; i++) {
		if (!is_whitespace(line.text[i]))
			return false;
	}
	return true;
}


md_block_info
empty_info()
{
	md_block_info info;
	memset(&info, 0, sizeof(info));
	info.info = "";
	return info;
}


void
append_utf8(MdBuffer& out, unsigned long code)
{
	if (code == 0 || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff))
		code = 0xfffd;

	if (code < 0x80) {
		out.Append((char)code);
	} else if (code < 0x800) {
		out.Append((char)(0xc0 | (code >> 6)));
		out.Append((char)(0x80 | (code & 0x3f)));
	} else if (code < 0x10000) {
		out.Append((char)(0xe0 | (code >> 12)));
		out.Append((char)(0x80 | ((code >> 6) & 0x3f)));
		out.Append((char)(0x80 | (code & 0x3f)));
	} else {
		out.Append((char)(0xf0 | (code >> 18)));
		out.Append((char)(0x80 | ((code >> 12) & 0x3f)));
		out.Append((char)(0x80 | ((code >> 6) & 0x3f)));
		out.Append((char)(0x80 | (code & 0x3f)));
	}
}


// The entities people actually type. Anything else stays literal text.
const char* const kEntities[][2] = {
	{ "amp", "&" }, { "lt", "<" }, { "gt", ">" }, { "quot", "\"" },
	{ "apos", "'" }, { "nbsp", "\xc2\xa0" }, { "copy", "\xc2\xa9" },
	{ "reg", "\xc2\xae" }, { "trade", "\xe2\x84\xa2" },
	{ "hellip", "\xe2\x80\xa6" }, { "mdash", "\xe2\x80\x94" },
	{ "ndash", "\xe2\x80\x93" }, { "lsquo", "\xe2\x80\x98" },
	{ "rsquo", "\xe2\x80\x99" }, { "ldquo", "\xe2\x80\x9c" },
	{ "rdquo", "\xe2\x80\x9d" }, { "laquo", "\xc2\xab" },
	{ "raquo", "\xc2\xbb" }, { "middot", "\xc2\xb7" },
	{ "bull", "\xe2\x80\xa2" }, { "times", "\xc3\x97" },
	{ "divide", "\xc3\xb7" }, { "deg", "\xc2\xb0" },
	{ "plusmn", "\xc2\xb1" }, { "sect", "\xc2\xa7" },
	{ "para", "\xc2\xb6" }, { "euro", "\xe2\x82\xac" },
	{ "yen", "\xc2\xa5" }, { "pound", "\xc2\xa3" }, { "cent", "\xc2\xa2" },
	{ "larr", "\xe2\x86\x90" }, { "rarr", "\xe2\x86\x92" },
	{ "uarr", "\xe2\x86\x91" }, { "darr", "\xe2\x86\x93" },
	{ "harr", "\xe2\x86\x94" }, { "hearts", "\xe2\x99\xa5" }
};


// Decodes "&name;" or "&#123;" at text[0]. Returns the length consumed, or 0.
int
decode_entity(const char* text, int length, MdBuffer& out)
{
	int semicolon = 1;
	while (semicolon < length && semicolon < 34 && text[semicolon] != ';')
		semicolon++;
	if (semicolon >= length || text[semicolon] != ';' || semicolon < 2)
		return 0;

	const char* name = text + 1;
	int nameLength = semicolon - 1;

	if (name[0] == '#') {
		unsigned long code = 0;
		int digits = 0;
		if (nameLength > 1 && (name[1] == 'x' || name[1] == 'X')) {
			for (int i = 2; i < nameLength; i++, digits++) {
				if (!isxdigit((unsigned char)name[i]) || digits >= 6)
					return 0;
				char c = (char)tolower((unsigned char)name[i]);
				code = code * 16 + (c <= '9' ? c - '0' : c - 'a' + 10);
			}
		} else {
			for (int i = 1; i < nameLength; i++, digits++) {
				if (!isdigit((unsigned char)name[i]) || digits >= 7)
					return 0;
				code = code * 10 + (name[i] - '0');
			}
		}
		if (digits == 0)
			return 0;
		append_utf8(out, code);
		return semicolon + 1;
	}

	for (size_t i = 0; i < sizeof(kEntities) / sizeof(kEntities[0]); i++) {
		if ((int)strlen(kEntities[i][0]) == nameLength
			&& strncmp(kEntities[i][0], name, nameLength) == 0) {
			out.Append(kEntities[i][1]);
			return semicolon + 1;
		}
	}
	return 0;
}


// #pragma mark - block syntax


bool
fence_open(const char* text, int length, char* fenceChar, int* fenceLength,
	const char** info, int* infoLength)
{
	if (length < 3 || (text[0] != '`' && text[0] != '~'))
		return false;

	char c = text[0];
	int count = 0;
	while (count < length && text[count] == c)
		count++;
	if (count < 3)
		return false;

	int start = count;
	while (start < length && is_space(text[start]))
		start++;
	int end = length;
	while (end > start && is_space(text[end - 1]))
		end--;

	// A backtick fence's info string cannot hold a backtick, or "```a```"
	// on one line would open a block instead of being a code span.
	if (c == '`' && memchr(text + start, '`', end - start) != NULL)
		return false;

	*fenceChar = c;
	*fenceLength = count;
	*info = text + start;
	*infoLength = end - start;
	return true;
}


bool
atx_heading(const char* text, int length, int* level, int* start, int* end)
{
	int hashes = 0;
	while (hashes < length && text[hashes] == '#')
		hashes++;
	if (hashes < 1 || hashes > 6)
		return false;
	if (hashes < length && !is_space(text[hashes]))
		return false;

	int contentStart = hashes;
	while (contentStart < length && is_space(text[contentStart]))
		contentStart++;
	int contentEnd = length;
	while (contentEnd > contentStart && is_space(text[contentEnd - 1]))
		contentEnd--;

	// An optional closing run of '#', which has to stand apart.
	int closing = contentEnd;
	while (closing > contentStart && text[closing - 1] == '#')
		closing--;
	if (closing == contentStart)
		contentEnd = contentStart;
	else if (closing < contentEnd && is_space(text[closing - 1])) {
		contentEnd = closing;
		while (contentEnd > contentStart && is_space(text[contentEnd - 1]))
			contentEnd--;
	}

	*level = hashes;
	*start = contentStart;
	*end = contentEnd;
	return true;
}


bool
is_rule(const char* text, int length)
{
	if (length < 3)
		return false;
	char c = text[0];
	if (c != '-' && c != '*' && c != '_')
		return false;

	int count = 0;
	for (int i = 0; i < length; i++) {
		if (text[i] == c)
			count++;
		else if (!is_space(text[i]))
			return false;
	}
	return count >= 3;
}


int
setext_level(const Line& line)
{
	int indent = leading_spaces(line);
	if (indent >= 4 || indent >= line.length)
		return 0;

	const char* text = line.text + indent;
	int length = line.length - indent;
	char c = text[0];
	if (c != '=' && c != '-')
		return 0;

	int i = 0;
	while (i < length && text[i] == c)
		i++;
	while (i < length && is_space(text[i]))
		i++;
	if (i != length)
		return 0;
	return c == '=' ? 1 : 2;
}


struct ListMarker {
	bool	ordered;
	char	character;		// the bullet, or the '.' or ')' after a number
	int		start;
	int		content;		// where the item's text starts on its line
	bool	empty;
};


bool
list_marker(const Line& line, ListMarker* marker)
{
	int indent = leading_spaces(line);
	if (indent >= 4)
		return false;

	const char* text = line.text;
	int length = line.length;
	int position = indent;
	if (position >= length)
		return false;

	if (text[position] == '-' || text[position] == '+'
		|| text[position] == '*') {
		marker->ordered = false;
		marker->character = text[position];
		marker->start = 1;
		position++;
	} else {
		int digits = position;
		while (digits < length && isdigit((unsigned char)text[digits])
			&& digits - position < 9) {
			digits++;
		}
		if (digits == position || digits >= length
			|| (text[digits] != '.' && text[digits] != ')')) {
			return false;
		}
		marker->ordered = true;
		marker->character = text[digits];
		marker->start = atoi(text + position);
		position = digits + 1;
	}

	if (position < length && !is_space(text[position]))
		return false;

	int markerEnd = position;
	int spaces = 0;
	while (position < length && is_space(text[position])) {
		position++;
		spaces++;
	}

	if (position == length) {
		marker->empty = true;
		marker->content = markerEnd + 1;
	} else if (spaces >= 5) {
		// The text is an indented code block inside the item.
		marker->empty = false;
		marker->content = markerEnd + 1;
	} else {
		marker->empty = false;
		marker->content = position;
	}
	return true;
}


// Whether a line starts a block that ends a running paragraph.
bool
interrupts_paragraph(const Line& line)
{
	int indent = leading_spaces(line);
	if (indent >= 4 || indent >= line.length)
		return false;

	const char* text = line.text + indent;
	int length = line.length - indent;

	char fenceChar;
	int fenceLength, infoLength, level, start, end;
	const char* info;
	if (fence_open(text, length, &fenceChar, &fenceLength, &info, &infoLength)
		|| atx_heading(text, length, &level, &start, &end)
		|| is_rule(text, length) || text[0] == '>') {
		return true;
	}

	// Only a list that starts at one may cut into a paragraph, so that a
	// sentence wrapped before "1984. was a year" stays a sentence.
	ListMarker marker;
	return list_marker(line, &marker) && !marker.empty
		&& (!marker.ordered || marker.start == 1);
}


struct Cell {
	const char*	text;
	int			length;
	bool		escapedPipe;
};


// Splits a table row at its unescaped pipes; the outer pipes are optional.
void
split_row(const Line& line, Array<Cell>& cells)
{
	const char* text = line.text;
	int length = line.length;
	while (length > 0 && is_whitespace(text[0])) {
		text++;
		length--;
	}
	while (length > 0 && is_whitespace(text[length - 1]))
		length--;

	if (length > 0 && text[0] == '|') {
		text++;
		length--;
	}
	if (length > 0 && text[length - 1] == '|'
		&& (length < 2 || text[length - 2] != '\\')) {
		length--;
	}

	int start = 0;
	bool escaped = false;
	for (int i = 0; i <= length; i++) {
		if (i < length && text[i] == '\\' && i + 1 < length) {
			if (text[i + 1] == '|')
				escaped = true;
			i++;
			continue;
		}
		if (i < length && text[i] != '|')
			continue;

		int cellStart = start;
		int cellEnd = i;
		while (cellStart < cellEnd && is_whitespace(text[cellStart]))
			cellStart++;
		while (cellEnd > cellStart && is_whitespace(text[cellEnd - 1]))
			cellEnd--;

		Cell cell;
		cell.text = text + cellStart;
		cell.length = cellEnd - cellStart;
		cell.escapedPipe = escaped;
		cells.Add(cell);

		start = i + 1;
		escaped = false;
	}
}


bool
has_pipe(const Line& line)
{
	for (int i = 0; i < line.length; i++) {
		if (line.text[i] == '\\')
			i++;
		else if (line.text[i] == '|')
			return true;
	}
	return false;
}


bool
delimiter_row(const Line& line, Array<int>& aligns)
{
	if (!has_pipe(line) || leading_spaces(line) >= 4)
		return false;

	Array<Cell> cells;
	split_row(line, cells);
	if (cells.Count() == 0)
		return false;

	for (int i = 0; i < cells.Count(); i++) {
		const char* text = cells[i].text;
		int length = cells[i].length;
		bool left = length > 0 && text[0] == ':';
		bool right = length > 1 && text[length - 1] == ':';
		int dashStart = left ? 1 : 0;
		int dashEnd = right ? length - 1 : length;
		if (dashEnd <= dashStart)
			return false;
		for (int j = dashStart; j < dashEnd; j++) {
			if (text[j] != '-')
				return false;
		}

		int align = MD_ALIGN_NONE;
		if (left && right)
			align = MD_ALIGN_CENTER;
		else if (right)
			align = MD_ALIGN_RIGHT;
		else if (left)
			align = MD_ALIGN_LEFT;
		aligns.Add(align);
	}
	return true;
}


bool
table_start(const Line& header, const Line& delimiter)
{
	if (is_blank(header) || leading_spaces(header) >= 4 || !has_pipe(header))
		return false;

	Array<int> aligns;
	if (!delimiter_row(delimiter, aligns))
		return false;

	Array<Cell> cells;
	split_row(header, cells);
	return cells.Count() == aligns.Count();
}


// #pragma mark - inline tokens


enum token_kind {
	kTokenText = 0,
	kTokenDelimiter,
	kTokenCode,
	kTokenLink,
	kTokenImage,
	kTokenAutolink,
	kTokenBreak
};

const int kMaxSpansPerRun = 8;


struct Token {
	int				kind;
	const char*		text;		// text, code, delimiter run, link content
	int				length;
	const char*		url;
	int				urlLength;
	const char*		title;
	int				titleLength;

	char			delimiter;
	int				count;		// delimiter characters not yet matched
	int				originalCount;
	bool			canOpen;
	bool			canClose;
	bool			active;
	bool			hard;		// line break

	unsigned char	opens[kMaxSpansPerRun];
	int				openCount;
	unsigned char	closes[kMaxSpansPerRun];
	int				closeCount;
};


Token
make_token(int kind, const char* text, int length)
{
	Token token;
	memset(&token, 0, sizeof(token));
	token.kind = kind;
	token.text = text;
	token.length = length;
	return token;
}


// Matches emphasis delimiters, as in CommonMark's "process emphasis".
void
process_emphasis(Array<Token>& tokens)
{
	for (int c = 0; c < tokens.Count(); c++) {
		Token& closer = tokens[c];
		if (closer.kind != kTokenDelimiter || !closer.canClose
			|| !closer.active) {
			continue;
		}

		while (closer.count > 0) {
			int found = -1;
			for (int o = c - 1; o >= 0; o--) {
				Token& opener = tokens[o];
				if (opener.kind != kTokenDelimiter || !opener.active
					|| opener.count == 0 || !opener.canOpen
					|| opener.delimiter != closer.delimiter) {
					continue;
				}
				// The "rule of three": a run that could both open and close
				// only pairs up when the lengths do not add to a multiple of
				// three, so "*a**b*" is not read as nested emphasis.
				if ((opener.canClose || closer.canOpen)
					&& (opener.originalCount + closer.originalCount) % 3 == 0
					&& !(opener.originalCount % 3 == 0
						&& closer.originalCount % 3 == 0)) {
					continue;
				}
				found = o;
				break;
			}
			if (found < 0)
				break;

			Token& opener = tokens[found];
			if (opener.openCount >= kMaxSpansPerRun
				|| closer.closeCount >= kMaxSpansPerRun) {
				break;
			}

			int use = opener.count >= 2 && closer.count >= 2 ? 2 : 1;
			unsigned char span = use == 2 ? MD_STRONG : MD_EMPHASIS;
			opener.opens[opener.openCount++] = span;
			closer.closes[closer.closeCount++] = span;
			opener.count -= use;
			closer.count -= use;

			// Whatever lies between can no longer pair with anything outside.
			for (int k = found + 1; k < c; k++) {
				if (tokens[k].kind == kTokenDelimiter)
					tokens[k].active = false;
			}
		}

		if (closer.count > 0 && !closer.canOpen)
			closer.active = false;
	}
}


// Collects only the text, for an image's alt attribute.
class PlainRenderer : public MdRenderer {
public:
	PlainRenderer(MdBuffer& out) : fOut(out) {}

	virtual void BeginBlock(md_block_type, const md_block_info&) {}
	virtual void EndBlock(md_block_type, const md_block_info&) {}
	virtual void Text(const char* text, size_t length)
		{ fOut.Append(text, length); }
	virtual void BeginSpan(md_span_type, const char*, size_t, const char*,
		size_t) {}
	virtual void EndSpan(md_span_type) {}
	virtual void Image(const char*, size_t, const char* alt, size_t altLength,
		const char*, size_t)
		{ fOut.Append(alt, altLength); }
	virtual void LineBreak(bool) { fOut.Append(' '); }

private:
	MdBuffer&	fOut;
};


// Swallows everything: list items are parsed once without output to find
// out whether the list is loose before any of it is written.
class NullRenderer : public MdRenderer {
public:
	virtual void BeginBlock(md_block_type, const md_block_info&) {}
	virtual void EndBlock(md_block_type, const md_block_info&) {}
	virtual void Text(const char*, size_t) {}
	virtual void BeginSpan(md_span_type, const char*, size_t, const char*,
		size_t) {}
	virtual void EndSpan(md_span_type) {}
	virtual void Image(const char*, size_t, const char*, size_t, const char*,
		size_t) {}
	virtual void LineBreak(bool) {}
};


// #pragma mark - Parser


class Parser {
public:
								Parser() {}

			bool				ParseBlocks(const Line* lines, int count,
									bool tight, int depth,
									MdRenderer& renderer);
			void				ParseInline(const char* text, int length,
									MdRenderer& renderer, bool inLink);

			Arena				fArena;

private:
			int					_IndentedCode(const Line* lines, int count,
									int index, MdRenderer& renderer);
			int					_FencedCode(const Line* lines, int count,
									int index, MdRenderer& renderer);
			int					_Quote(const Line* lines, int count,
									int index, int depth,
									MdRenderer& renderer);
			int					_List(const Line* lines, int count,
									int index, int depth,
									MdRenderer& renderer);
			int					_Table(const Line* lines, int count,
									int index, MdRenderer& renderer);
			int					_Paragraph(const Line* lines, int count,
									int index, bool tight,
									MdRenderer& renderer);

			void				_Heading(int level, const char* text,
									int length, MdRenderer& renderer);
			void				_Cell(const Cell& cell, MdRenderer& renderer);

			int					_Link(const char* text, int length,
									int start, Token& token);
			int					_Autolink(const char* text, int length,
									int start, Token& token);
			void				_Emit(Array<Token>& tokens,
									MdRenderer& renderer, bool inLink);

			const char*			_Unescape(const char* text, int length,
									int* resultLength);
};


bool
Parser::ParseBlocks(const Line* lines, int count, bool tight, int depth,
	MdRenderer& renderer)
{
	bool sawBlank = false;
	bool blankBetween = false;
	bool anyBlock = false;

	int i = 0;
	while (i < count) {
		const Line& line = lines[i];
		if (is_blank(line)) {
			sawBlank = true;
			i++;
			continue;
		}
		if (anyBlock && sawBlank)
			blankBetween = true;
		sawBlank = false;
		anyBlock = true;

		int indent = leading_spaces(line);
		if (indent >= 4) {
			i = _IndentedCode(lines, count, i, renderer);
			continue;
		}

		const char* text = line.text + indent;
		int length = line.length - indent;

		char fenceChar;
		int fenceLength, infoLength, level, start, end;
		const char* info;
		if (fence_open(text, length, &fenceChar, &fenceLength, &info,
				&infoLength)) {
			i = _FencedCode(lines, count, i, renderer);
			continue;
		}

		if (atx_heading(text, length, &level, &start, &end)) {
			_Heading(level, text + start, end - start, renderer);
			i++;
			continue;
		}

		if (is_rule(text, length)) {
			md_block_info rule = empty_info();
			renderer.BeginBlock(MD_RULE, rule);
			renderer.EndBlock(MD_RULE, rule);
			i++;
			continue;
		}

		if (text[0] == '>') {
			i = _Quote(lines, count, i, depth, renderer);
			continue;
		}

		ListMarker marker;
		if (list_marker(line, &marker)) {
			i = _List(lines, count, i, depth, renderer);
			continue;
		}

		if (i + 1 < count && table_start(line, lines[i + 1])) {
			i = _Table(lines, count, i, renderer);
			continue;
		}

		i = _Paragraph(lines, count, i, tight, renderer);
	}

	return blankBetween;
}


int
Parser::_IndentedCode(const Line* lines, int count, int index,
	MdRenderer& renderer)
{
	int last = index;
	int i = index;
	while (i < count) {
		if (is_blank(lines[i])) {
			i++;
			continue;
		}
		if (leading_spaces(lines[i]) < 4)
			break;
		last = i;
		i++;
	}

	MdBuffer code;
	for (int k = index; k <= last; k++) {
		if (lines[k].length > 4)
			code.Append(lines[k].text + 4, lines[k].length - 4);
		code.Append('\n');
	}

	md_block_info info = empty_info();
	renderer.BeginBlock(MD_CODE_BLOCK, info);
	renderer.Text(code.String(), code.Length());
	renderer.EndBlock(MD_CODE_BLOCK, info);

	// Trailing blank lines are left to the caller, which counts them.
	return last + 1;
}


int
Parser::_FencedCode(const Line* lines, int count, int index,
	MdRenderer& renderer)
{
	const Line& open = lines[index];
	int indent = leading_spaces(open);

	char fenceChar;
	int fenceLength, infoLength;
	const char* infoText;
	fence_open(open.text + indent, open.length - indent, &fenceChar,
		&fenceLength, &infoText, &infoLength);

	MdBuffer code;
	int i = index + 1;
	while (i < count) {
		const Line& line = lines[i];
		int spaces = leading_spaces(line);
		if (spaces < 4) {
			const char* text = line.text + spaces;
			int length = line.length - spaces;
			int run = 0;
			while (run < length && text[run] == fenceChar)
				run++;
			int rest = run;
			while (rest < length && is_space(text[rest]))
				rest++;
			if (run >= fenceLength && rest == length) {
				i++;
				break;
			}
		}

		// The content loses as much indentation as the fence had.
		int strip = spaces < indent ? spaces : indent;
		code.Append(line.text + strip, line.length - strip);
		code.Append('\n');
		i++;
	}

	md_block_info info = empty_info();
	info.info = infoText;
	info.infoLength = infoLength;
	renderer.BeginBlock(MD_CODE_BLOCK, info);
	renderer.Text(code.String(), code.Length());
	renderer.EndBlock(MD_CODE_BLOCK, info);
	return i;
}


int
Parser::_Quote(const Line* lines, int count, int index, int depth,
	MdRenderer& renderer)
{
	Array<Line> inner;
	bool lazyAllowed = false;

	int i = index;
	while (i < count) {
		const Line& line = lines[i];
		int indent = leading_spaces(line);
		if (indent < 4 && indent < line.length && line.text[indent] == '>') {
			int position = indent + 1;
			if (position < line.length && is_space(line.text[position]))
				position++;
			Line stripped = make_line(line.text + position,
				line.length - position);
			inner.Add(stripped);
			lazyAllowed = !is_blank(stripped)
				&& leading_spaces(stripped) < 4
				&& !interrupts_paragraph(stripped);
			i++;
			continue;
		}

		// "Lazy" continuation: a paragraph in a quote may go on without the
		// '>' on its following lines.
		if (lazyAllowed && !is_blank(line) && !interrupts_paragraph(line)
			&& setext_level(line) == 0) {
			inner.Add(line);
			i++;
			continue;
		}
		break;
	}

	md_block_info info = empty_info();
	renderer.BeginBlock(MD_QUOTE, info);
	ParseBlocks(inner.Items(), inner.Count(), false, depth, renderer);
	renderer.EndBlock(MD_QUOTE, info);
	return i;
}


struct ItemRange {
	int		start;
	int		end;
	int		task;
};


int
Parser::_List(const Line* lines, int count, int index, int depth,
	MdRenderer& renderer)
{
	Array<Line> itemLines;
	Array<ItemRange> items;
	bool loose = false;

	ListMarker first;
	list_marker(lines[index], &first);
	ListMarker marker = first;

	int i = index;
	while (true) {
		const Line& line = lines[i];
		int width = marker.content;

		ItemRange item;
		item.start = itemLines.Count();
		item.task = MD_TASK_NONE;

		Line firstLine;
		if (marker.empty)
			firstLine = make_line(line.text + line.length, 0);
		else {
			firstLine = make_line(line.text + marker.content,
				line.length - marker.content);
		}

		// A GitHub task list item: "- [ ] to do", "- [x] done".
		const char* t = firstLine.text;
		if (firstLine.length > 3 && t[0] == '['
			&& (t[1] == ' ' || t[1] == 'x' || t[1] == 'X') && t[2] == ']'
			&& is_space(t[3])) {
			item.task = t[1] == ' ' ? MD_TASK_OPEN : MD_TASK_DONE;
			int skip = 3;
			while (skip < firstLine.length && is_space(t[skip]))
				skip++;
			firstLine = make_line(t + skip, firstLine.length - skip);
		}
		itemLines.Add(firstLine);
		i++;

		int blankRun = 0;
		while (i < count) {
			const Line& next = lines[i];
			if (is_blank(next)) {
				// An item that starts with a blank line ends at the next one.
				if (marker.empty && itemLines.Count() - item.start == 1)
					break;
				itemLines.Add(make_line(next.text, 0));
				blankRun++;
				i++;
				continue;
			}

			int indent = leading_spaces(next);
			if (indent >= width) {
				itemLines.Add(make_line(next.text + width,
					next.length - width));
				blankRun = 0;
				i++;
				continue;
			}

			ListMarker other;
			if (list_marker(next, &other))
				break;

			if (blankRun == 0 && itemLines.Count() > item.start
				&& itemLines[itemLines.Count() - 1].length > 0
				&& !interrupts_paragraph(next) && setext_level(next) == 0) {
				itemLines.Add(make_line(next.text + indent,
					next.length - indent));
				i++;
				continue;
			}
			break;
		}

		// Blank lines at the end belong between items, not inside one.
		int end = itemLines.Count();
		int trailing = 0;
		while (end > item.start + 1 && is_blank(itemLines[end - 1])) {
			end--;
			trailing++;
		}
		itemLines.SetCount(end);
		item.end = end;
		items.Add(item);

		ListMarker next;
		if (i < count && list_marker(lines[i], &next)
			&& next.ordered == first.ordered
			&& next.character == first.character) {
			if (trailing > 0)
				loose = true;
			marker = next;
			continue;
		}

		i -= trailing;
		break;
	}

	NullRenderer probe;
	for (int k = 0; k < items.Count() && !loose; k++) {
		if (ParseBlocks(itemLines.Items() + items[k].start,
				items[k].end - items[k].start, false, depth + 1, probe)) {
			loose = true;
		}
	}

	md_block_info info = empty_info();
	info.ordered = first.ordered;
	info.start = first.start;
	info.tight = !loose;
	info.level = depth + 1;
	renderer.BeginBlock(MD_LIST, info);

	for (int k = 0; k < items.Count(); k++) {
		md_block_info itemInfo = info;
		itemInfo.task = items[k].task;
		renderer.BeginBlock(MD_LIST_ITEM, itemInfo);
		ParseBlocks(itemLines.Items() + items[k].start,
			items[k].end - items[k].start, !loose, depth + 1, renderer);
		renderer.EndBlock(MD_LIST_ITEM, itemInfo);
	}

	renderer.EndBlock(MD_LIST, info);
	return i;
}


void
Parser::_Cell(const Cell& cell, MdRenderer& renderer)
{
	if (!cell.escapedPipe) {
		ParseInline(cell.text, cell.length, renderer, false);
		return;
	}

	// "\|" is a pipe inside a cell, even inside a code span.
	MdBuffer text;
	for (int i = 0; i < cell.length; i++) {
		if (cell.text[i] == '\\' && i + 1 < cell.length
			&& cell.text[i + 1] == '|') {
			continue;
		}
		text.Append(cell.text[i]);
	}
	const char* copy = fArena.Copy(text.String(), text.Length());
	if (copy != NULL)
		ParseInline(copy, (int)text.Length(), renderer, false);
}


int
Parser::_Table(const Line* lines, int count, int index, MdRenderer& renderer)
{
	Array<int> aligns;
	delimiter_row(lines[index + 1], aligns);
	int columns = aligns.Count();

	md_block_info info = empty_info();
	info.columns = columns;
	renderer.BeginBlock(MD_TABLE, info);

	md_block_info part = info;
	renderer.BeginBlock(MD_TABLE_HEAD, part);
	renderer.BeginBlock(MD_TABLE_ROW, part);
	{
		Array<Cell> cells;
		split_row(lines[index], cells);
		for (int c = 0; c < columns; c++) {
			md_block_info cellInfo = info;
			cellInfo.header = true;
			cellInfo.align = aligns[c];
			renderer.BeginBlock(MD_TABLE_CELL, cellInfo);
			_Cell(cells[c], renderer);
			renderer.EndBlock(MD_TABLE_CELL, cellInfo);
		}
	}
	renderer.EndBlock(MD_TABLE_ROW, part);
	renderer.EndBlock(MD_TABLE_HEAD, part);

	int i = index + 2;
	bool body = false;
	while (i < count && !is_blank(lines[i]) && !interrupts_paragraph(lines[i])) {
		if (!body) {
			renderer.BeginBlock(MD_TABLE_BODY, part);
			body = true;
		}

		Array<Cell> cells;
		split_row(lines[i], cells);
		renderer.BeginBlock(MD_TABLE_ROW, part);
		for (int c = 0; c < columns; c++) {
			md_block_info cellInfo = info;
			cellInfo.align = aligns[c];
			renderer.BeginBlock(MD_TABLE_CELL, cellInfo);
			if (c < cells.Count())
				_Cell(cells[c], renderer);
			renderer.EndBlock(MD_TABLE_CELL, cellInfo);
		}
		renderer.EndBlock(MD_TABLE_ROW, part);
		i++;
	}
	if (body)
		renderer.EndBlock(MD_TABLE_BODY, part);

	renderer.EndBlock(MD_TABLE, info);
	return i;
}


void
Parser::_Heading(int level, const char* text, int length,
	MdRenderer& renderer)
{
	md_block_info info = empty_info();
	info.level = level;
	renderer.BeginBlock(MD_HEADING, info);
	ParseInline(text, length, renderer, false);
	renderer.EndBlock(MD_HEADING, info);
}


int
Parser::_Paragraph(const Line* lines, int count, int index, bool tight,
	MdRenderer& renderer)
{
	int i = index + 1;
	int setext = 0;
	while (i < count) {
		const Line& line = lines[i];
		if (is_blank(line))
			break;
		setext = setext_level(line);
		if (setext != 0)
			break;
		if (interrupts_paragraph(line))
			break;
		if (i + 1 < count && table_start(line, lines[i + 1]))
			break;
		i++;
	}

	MdBuffer joined;
	for (int k = index; k < i; k++) {
		const char* text = lines[k].text;
		int length = lines[k].length;
		while (length > 0 && is_space(text[0])) {
			text++;
			length--;
		}
		if (k > index)
			joined.Append('\n');
		joined.Append(text, length);
	}
	size_t end = joined.Length();
	while (end > 0 && is_whitespace(joined.String()[end - 1]))
		end--;
	joined.Truncate(end);

	const char* text = fArena.Copy(joined.String(), joined.Length());
	int length = text != NULL ? (int)joined.Length() : 0;

	if (setext != 0) {
		_Heading(setext, text, length, renderer);
		return i + 1;
	}

	md_block_info info = empty_info();
	info.tight = tight;
	renderer.BeginBlock(MD_PARAGRAPH, info);
	ParseInline(text, length, renderer, false);
	renderer.EndBlock(MD_PARAGRAPH, info);
	return i;
}


// #pragma mark - inline parsing


const char*
Parser::_Unescape(const char* text, int length, int* resultLength)
{
	MdBuffer out;
	for (int i = 0; i < length; i++) {
		if (text[i] == '\\' && i + 1 < length && is_punctuation(text[i + 1]))
			i++;
		else if (text[i] == '&') {
			int used = decode_entity(text + i, length - i, out);
			if (used > 0) {
				i += used - 1;
				continue;
			}
		}
		out.Append(text[i]);
	}

	const char* copy = fArena.Copy(out.String(), out.Length());
	*resultLength = copy != NULL ? (int)out.Length() : 0;
	return copy != NULL ? copy : "";
}


// Skips the code span starting at text[start] if it is closed. Returns the
// index after it, or start when there is no closing run.
static int
skip_code_span(const char* text, int length, int start)
{
	int run = 0;
	while (start + run < length && text[start + run] == '`')
		run++;

	int i = start + run;
	while (i < length) {
		if (text[i] != '`') {
			i++;
			continue;
		}
		int closing = 0;
		while (i + closing < length && text[i + closing] == '`')
			closing++;
		if (closing == run)
			return i + closing;
		i += closing;
	}
	return start;
}


// "[text](destination "title")" starting at text[start] == '['.
int
Parser::_Link(const char* text, int length, int start, Token& token)
{
	int depth = 1;
	int i = start + 1;
	while (i < length) {
		char c = text[i];
		if (c == '\\') {
			i += 2;
			continue;
		}
		if (c == '`') {
			int after = skip_code_span(text, length, i);
			if (after > i) {
				i = after;
				continue;
			}
			while (i < length && text[i] == '`')
				i++;
			continue;
		}
		if (c == '[')
			depth++;
		else if (c == ']' && --depth == 0)
			break;
		i++;
	}
	if (i >= length)
		return -1;

	int close = i;
	i++;
	if (i >= length || text[i] != '(')
		return -1;
	i++;
	while (i < length && is_whitespace(text[i]))
		i++;

	int urlStart = i;
	int urlEnd = i;
	if (i < length && text[i] == '<') {
		i++;
		urlStart = i;
		while (i < length && text[i] != '>' && text[i] != '<'
			&& text[i] != '\n') {
			if (text[i] == '\\')
				i++;
			i++;
		}
		if (i >= length || text[i] != '>')
			return -1;
		urlEnd = i;
		i++;
	} else {
		int parens = 0;
		while (i < length && !is_whitespace(text[i])
			&& (unsigned char)text[i] >= 0x20) {
			if (text[i] == '\\' && i + 1 < length
				&& is_punctuation(text[i + 1])) {
				i += 2;
				continue;
			}
			if (text[i] == '(')
				parens++;
			else if (text[i] == ')') {
				if (parens == 0)
					break;
				parens--;
			}
			i++;
		}
		urlEnd = i;
	}

	int spaceBeforeTitle = i;
	while (i < length && is_whitespace(text[i]))
		i++;

	int titleStart = 0;
	int titleEnd = 0;
	if (i < length && i > spaceBeforeTitle
		&& (text[i] == '"' || text[i] == '\'' || text[i] == '(')) {
		char closing = text[i] == '(' ? ')' : text[i];
		i++;
		titleStart = i;
		while (i < length && text[i] != closing) {
			if (text[i] == '\\')
				i++;
			i++;
		}
		if (i >= length)
			return -1;
		titleEnd = i;
		i++;
		while (i < length && is_whitespace(text[i]))
			i++;
	}

	if (i >= length || text[i] != ')')
		return -1;

	token.text = text + start + 1;
	token.length = close - start - 1;
	token.url = _Unescape(text + urlStart, urlEnd - urlStart,
		&token.urlLength);
	if (titleEnd > titleStart) {
		token.title = _Unescape(text + titleStart, titleEnd - titleStart,
			&token.titleLength);
	} else {
		token.title = "";
		token.titleLength = 0;
	}
	return i + 1;
}


// "<https://example.com>" or "<someone@example.com>".
int
Parser::_Autolink(const char* text, int length, int start, Token& token)
{
	int i = start + 1;
	if (i < length && isalpha((unsigned char)text[i])) {
		int scheme = i;
		while (i < length && (isalnum((unsigned char)text[i])
				|| text[i] == '+' || text[i] == '.' || text[i] == '-')) {
			i++;
		}
		if (i - scheme >= 2 && i - scheme <= 32 && i < length
			&& text[i] == ':') {
			while (i < length && text[i] != '>' && text[i] != '<'
				&& (unsigned char)text[i] > ' ') {
				i++;
			}
			if (i < length && text[i] == '>') {
				token.text = text + scheme;
				token.length = i - scheme;
				token.url = token.text;
				token.urlLength = token.length;
				token.title = "";
				return i + 1;
			}
		}
	}

	i = start + 1;
	int local = i;
	while (i < length && (isalnum((unsigned char)text[i])
			|| (text[i] != '\0' && strchr(".!#$%&'*+/=?^_`{|}~-", text[i])
				!= NULL))) {
		i++;
	}
	if (i == local || i >= length || text[i] != '@')
		return -1;
	i++;
	int domain = i;
	while (i < length && (isalnum((unsigned char)text[i]) || text[i] == '-'
			|| text[i] == '.')) {
		i++;
	}
	if (i == domain || i >= length || text[i] != '>')
		return -1;

	MdBuffer url;
	url.Append("mailto:");
	url.Append(text + local, i - local);
	token.text = text + local;
	token.length = i - local;
	token.url = fArena.Copy(url.String(), url.Length());
	token.urlLength = token.url != NULL ? (int)url.Length() : 0;
	if (token.url == NULL)
		token.url = "";
	token.title = "";
	return i + 1;
}


void
Parser::ParseInline(const char* text, int length, MdRenderer& renderer,
	bool inLink)
{
	Array<Token> tokens;
	int textStart = 0;
	int i = 0;

#define FLUSH_TEXT(end) \
	if ((end) > textStart) \
		tokens.Add(make_token(kTokenText, text + textStart, (end) - textStart))

	while (i < length) {
		char c = text[i];

		if (c == '\\' && i + 1 < length) {
			if (text[i + 1] == '\n') {
				FLUSH_TEXT(i);
				Token token = make_token(kTokenBreak, NULL, 0);
				token.hard = true;
				tokens.Add(token);
				i += 2;
				while (i < length && is_space(text[i]))
					i++;
				textStart = i;
				continue;
			}
			if (is_punctuation(text[i + 1])) {
				FLUSH_TEXT(i);
				tokens.Add(make_token(kTokenText, text + i + 1, 1));
				i += 2;
				textStart = i;
				continue;
			}
		}

		if (c == '`') {
			int run = 0;
			while (i + run < length && text[i + run] == '`')
				run++;
			int after = skip_code_span(text, length, i);
			if (after == i) {
				i += run;
				continue;
			}

			FLUSH_TEXT(i);
			MdBuffer code;
			for (int k = i + run; k < after - run; k++)
				code.Append(text[k] == '\n' ? ' ' : text[k]);
			const char* content = code.String();
			size_t contentLength = code.Length();
			bool allSpace = true;
			for (size_t k = 0; k < contentLength; k++) {
				if (content[k] != ' ')
					allSpace = false;
			}
			if (contentLength >= 2 && content[0] == ' '
				&& content[contentLength - 1] == ' ' && !allSpace) {
				content++;
				contentLength -= 2;
			}
			const char* copy = fArena.Copy(content, contentLength);
			if (copy != NULL) {
				tokens.Add(make_token(kTokenCode, copy, (int)contentLength));
			}
			i = after;
			textStart = i;
			continue;
		}

		if (c == '*' || c == '_') {
			int run = 0;
			while (i + run < length && text[i + run] == c)
				run++;

			char before = i > 0 ? text[i - 1] : '\n';
			char after = i + run < length ? text[i + run] : '\n';

			// CommonMark's flanking rules, with one change for Korean,
			// Japanese and Chinese: a non-ASCII neighbour counts like
			// whitespace or punctuation. Without it "**강조.**뒤" stays
			// literal, because the closing run sits between a full stop and
			// a letter, and CJK text has no space there to help.
			bool left = !is_whitespace(after)
				&& (!is_punctuation(after) || is_whitespace(before)
					|| is_punctuation(before) || is_non_ascii(before));
			bool right = !is_whitespace(before)
				&& (!is_punctuation(before) || is_whitespace(after)
					|| is_punctuation(after) || is_non_ascii(after));

			FLUSH_TEXT(i);
			Token token = make_token(kTokenDelimiter, text + i, run);
			token.delimiter = c;
			token.count = run;
			token.originalCount = run;
			token.active = true;
			if (c == '*') {
				token.canOpen = left;
				token.canClose = right;
			} else {
				token.canOpen = left && (!right || is_punctuation(before));
				token.canClose = right && (!left || is_punctuation(after));
			}
			tokens.Add(token);
			i += run;
			textStart = i;
			continue;
		}

		if ((c == '[' && !inLink)
			|| (c == '!' && i + 1 < length && text[i + 1] == '[')) {
			bool image = c == '!';
			Token token = make_token(image ? kTokenImage : kTokenLink, NULL, 0);
			int end = _Link(text, length, image ? i + 1 : i, token);
			if (end > 0) {
				FLUSH_TEXT(i);
				tokens.Add(token);
				i = end;
				textStart = i;
				continue;
			}
		}

		if (c == '<' && !inLink) {
			Token token = make_token(kTokenAutolink, NULL, 0);
			int end = _Autolink(text, length, i, token);
			if (end > 0) {
				FLUSH_TEXT(i);
				tokens.Add(token);
				i = end;
				textStart = i;
				continue;
			}
		}

		if (c == '&') {
			MdBuffer decoded;
			int used = decode_entity(text + i, length - i, decoded);
			if (used > 0) {
				FLUSH_TEXT(i);
				const char* copy = fArena.Copy(decoded.String(),
					decoded.Length());
				if (copy != NULL) {
					tokens.Add(make_token(kTokenText, copy,
						(int)decoded.Length()));
				}
				i += used;
				textStart = i;
				continue;
			}
		}

		if (c == '\n') {
			int end = i;
			while (end > textStart && text[end - 1] == ' ')
				end--;
			bool hard = i - end >= 2;
			FLUSH_TEXT(end);
			Token token = make_token(kTokenBreak, NULL, 0);
			token.hard = hard;
			tokens.Add(token);
			i++;
			while (i < length && is_space(text[i]))
				i++;
			textStart = i;
			continue;
		}

		i++;
	}
	FLUSH_TEXT(length);
#undef FLUSH_TEXT

	process_emphasis(tokens);
	_Emit(tokens, renderer, inLink);
}


void
Parser::_Emit(Array<Token>& tokens, MdRenderer& renderer, bool inLink)
{
	for (int i = 0; i < tokens.Count(); i++) {
		Token& token = tokens[i];
		switch (token.kind) {
			case kTokenText:
				renderer.Text(token.text, token.length);
				break;

			case kTokenCode:
				renderer.BeginSpan(MD_CODE, NULL, 0, NULL, 0);
				renderer.Text(token.text, token.length);
				renderer.EndSpan(MD_CODE);
				break;

			case kTokenDelimiter:
			{
				for (int k = 0; k < token.closeCount; k++)
					renderer.EndSpan((md_span_type)token.closes[k]);
				if (token.count > 0)
					renderer.Text(token.text, token.count);
				for (int k = token.openCount - 1; k >= 0; k--) {
					renderer.BeginSpan((md_span_type)token.opens[k], NULL, 0,
						NULL, 0);
				}
				break;
			}

			case kTokenLink:
				renderer.BeginSpan(MD_LINK, token.url, token.urlLength,
					token.title, token.titleLength);
				ParseInline(token.text, token.length, renderer, true);
				renderer.EndSpan(MD_LINK);
				break;

			case kTokenImage:
			{
				MdBuffer alt;
				PlainRenderer plain(alt);
				ParseInline(token.text, token.length, plain, inLink);
				renderer.Image(token.url, token.urlLength, alt.String(),
					alt.Length(), token.title, token.titleLength);
				break;
			}

			case kTokenAutolink:
				renderer.BeginSpan(MD_LINK, token.url, token.urlLength, "", 0);
				renderer.Text(token.text, token.length);
				renderer.EndSpan(MD_LINK);
				break;

			case kTokenBreak:
				renderer.LineBreak(token.hard);
				break;
		}
	}
}


}	// namespace


// #pragma mark - md_parse


void
md_parse(const char* text, size_t length, MdRenderer& renderer)
{
	Parser parser;
	Array<Line> lines;

	// Tabs in the indentation become spaces up to the next multiple of
	// four, so the block rules only ever count spaces.
	size_t start = 0;
	while (start <= length) {
		size_t end = start;
		while (end < length && text[end] != '\n')
			end++;
		if (start == length && length > 0 && text[length - 1] == '\n')
			break;

		size_t lineEnd = end;
		if (lineEnd > start && text[lineEnd - 1] == '\r')
			lineEnd--;

		const char* lineText = text + start;
		int lineLength = (int)(lineEnd - start);

		int lead = 0;
		bool tabbed = false;
		while (lead < lineLength && is_space(lineText[lead])) {
			if (lineText[lead] == '\t')
				tabbed = true;
			lead++;
		}
		if (tabbed) {
			MdBuffer expanded;
			int column = 0;
			for (int k = 0; k < lead; k++) {
				if (lineText[k] == '\t') {
					do {
						expanded.Append(' ');
						column++;
					} while (column % 4 != 0);
				} else {
					expanded.Append(' ');
					column++;
				}
			}
			expanded.Append(lineText + lead, lineLength - lead);
			const char* copy = parser.fArena.Copy(expanded.String(),
				expanded.Length());
			if (copy != NULL) {
				lineText = copy;
				lineLength = (int)expanded.Length();
			}
		}

		lines.Add(make_line(lineText, lineLength));
		if (end >= length)
			break;
		start = end + 1;
	}

	parser.ParseBlocks(lines.Items(), lines.Count(), false, 0, renderer);
}


// #pragma mark - HTML


namespace {


void
append_escaped(MdBuffer& out, const char* text, size_t length)
{
	size_t run = 0;
	for (size_t i = 0; i < length; i++) {
		const char* entity = NULL;
		switch (text[i]) {
			case '&': entity = "&amp;"; break;
			case '<': entity = "&lt;"; break;
			case '>': entity = "&gt;"; break;
			case '"': entity = "&quot;"; break;
		}
		if (entity == NULL)
			continue;
		out.Append(text + run, i - run);
		out.Append(entity);
		run = i + 1;
	}
	out.Append(text + run, length - run);
}


// Percent-encodes what does not belong in a URL (spaces, non-ASCII bytes)
// and escapes the rest for an attribute value, as cmark does.
void
append_url(MdBuffer& out, const char* url, size_t length)
{
	static const char* const kHex = "0123456789ABCDEF";
	for (size_t i = 0; i < length; i++) {
		unsigned char c = (unsigned char)url[i];
		if (c == '&')
			out.Append("&amp;");
		else if (c == '\'')
			out.Append("&#x27;");
		else if (c != 0 && c < 0x80 && (isalnum(c)
				|| strchr("-_.!~*();/?:@=+$,%#", c) != NULL)) {
			out.Append((char)c);
		} else {
			out.Append('%');
			out.Append(kHex[c >> 4]);
			out.Append(kHex[c & 0xf]);
		}
	}
}


bool
has_prefix_nocase(const char* text, size_t length, const char* prefix)
{
	size_t prefixLength = strlen(prefix);
	if (length < prefixLength)
		return false;
	for (size_t i = 0; i < prefixLength; i++) {
		if (tolower((unsigned char)text[i]) != prefix[i])
			return false;
	}
	return true;
}


// Script URLs never make it into a link; data: only into an image.
bool
is_unsafe_url(const char* url, size_t length, bool image)
{
	size_t start = 0;
	while (start < length && is_whitespace(url[start]))
		start++;
	url += start;
	length -= start;

	if (has_prefix_nocase(url, length, "javascript:")
		|| has_prefix_nocase(url, length, "vbscript:")) {
		return true;
	}
	if (has_prefix_nocase(url, length, "data:"))
		return !image || !has_prefix_nocase(url, length, "data:image/");
	return false;
}


const char* const kStyleSheet =
	":root { color-scheme: light dark; }\n"
	"body {\n"
	"  margin: 0; padding: 2em 1em;\n"
	"  font-family: \"Noto Sans\", \"Noto Sans CJK KR\", \"Noto Sans CJK JP\",\n"
	"    \"Apple SD Gothic Neo\", \"Hiragino Sans\", \"Malgun Gothic\",\n"
	"    \"Yu Gothic\", system-ui, sans-serif;\n"
	"  font-size: 16px; line-height: 1.65;\n"
	"  color: #37352f; background: #fff;\n"
	"  word-wrap: break-word; overflow-wrap: break-word;\n"
	"}\n"
	"main { max-width: 46em; margin: 0 auto; }\n"
	"h1, h2, h3, h4, h5, h6 { line-height: 1.3; margin: 1.4em 0 0.5em; }\n"
	"h1 { font-size: 1.9em; border-bottom: 1px solid #e3e2de;"
	" padding-bottom: 0.2em; }\n"
	"h2 { font-size: 1.5em; border-bottom: 1px solid #e3e2de;"
	" padding-bottom: 0.15em; }\n"
	"h3 { font-size: 1.25em; }\n"
	"h4 { font-size: 1.05em; }\n"
	"h5, h6 { font-size: 1em; color: #6e6c66; }\n"
	"p, ul, ol, blockquote, pre, table { margin: 0 0 1em; }\n"
	"a { color: #2d69af; }\n"
	"code, pre { font-family: \"Noto Sans Mono\", \"DejaVu Sans Mono\",\n"
	"  Menlo, Consolas, monospace; font-size: 0.9em; }\n"
	"code { background: #f2f1ee; color: #be3c3c; padding: 0.1em 0.3em;"
	" border-radius: 3px; }\n"
	"pre { background: #f6f5f2; padding: 0.8em 1em; overflow-x: auto;"
	" border-radius: 4px; line-height: 1.45; }\n"
	"pre code { background: none; color: inherit; padding: 0;"
	" font-size: 1em; }\n"
	"blockquote { margin-left: 0; padding: 0 1em; color: #6e6c66;"
	" border-left: 4px solid #e3e2de; }\n"
	"hr { border: 0; border-top: 1px solid #e3e2de; margin: 1.5em 0; }\n"
	"ul, ol { padding-left: 1.8em; }\n"
	"li > p { margin: 0.3em 0; }\n"
	"li:has(> input[type=checkbox]) { list-style: none; }\n"
	"li > input[type=checkbox] { margin: 0 0.4em 0 -1.4em; }\n"
	"img { max-width: 100%; height: auto; }\n"
	"table { border-collapse: collapse; display: block; overflow-x: auto; }\n"
	"th, td { border: 1px solid #d9d8d4; padding: 0.35em 0.75em; }\n"
	"th { background: #f6f5f2; }\n"
	"@media (prefers-color-scheme: dark) {\n"
	"  body { color: #d6d3cd; background: #1b1b1c; }\n"
	"  h1, h2, hr, blockquote { border-color: #3a3936; }\n"
	"  h5, h6, blockquote { color: #96938d; }\n"
	"  a { color: #6ea5e1; }\n"
	"  code { background: #2a2a2b; color: #e06e6e; }\n"
	"  pre, th { background: #242425; }\n"
	"  th, td { border-color: #3a3936; }\n"
	"}\n"
	"@media print {\n"
	"  body { padding: 0; }\n"
	"  pre { white-space: pre-wrap; }\n"
	"}\n";


class HtmlRenderer : public MdRenderer {
public:
	HtmlRenderer(MdBuffer& out, const md_html_options& options)
		:
		fOut(out),
		fOptions(options),
		fItemOpen(false),
		fPendingNewline(false),
		fPendingTask(MD_TASK_NONE),
		fInHeading(false),
		fHaveTitle(false)
	{
	}

	const MdBuffer& Title() const { return fTitle; }

	virtual void BeginBlock(md_block_type type, const md_block_info& info)
	{
		// Mirrors cmark's layout: "<li>text" for a tight item, "<li>\n<p>"
		// for a loose one, a newline before a list nested in a tight item.
		if (fPendingNewline
			|| (fItemOpen && !(type == MD_PARAGRAPH && info.tight))) {
			fOut.Append('\n');
		}
		fPendingNewline = false;
		fItemOpen = false;

		switch (type) {
			case MD_PARAGRAPH:
				if (!info.tight)
					fOut.Append("<p>");
				break;
			case MD_HEADING:
				fOut.Append("<h");
				fOut.AppendInt(info.level);
				fOut.Append('>');
				fInHeading = !fHaveTitle;
				break;
			case MD_CODE_BLOCK:
			{
				fOut.Append("<pre><code");
				size_t word = 0;
				while (word < info.infoLength && !is_space(info.info[word]))
					word++;
				if (word > 0) {
					fOut.Append(" class=\"language-");
					append_escaped(fOut, info.info, word);
					fOut.Append('"');
				}
				fOut.Append('>');
				break;
			}
			case MD_QUOTE:
				fOut.Append("<blockquote>\n");
				break;
			case MD_LIST:
				if (!info.ordered)
					fOut.Append("<ul>\n");
				else if (info.start != 1) {
					fOut.Append("<ol start=\"");
					fOut.AppendInt(info.start);
					fOut.Append("\">\n");
				} else
					fOut.Append("<ol>\n");
				break;
			case MD_LIST_ITEM:
				fOut.Append("<li>");
				fItemOpen = true;
				fPendingTask = info.task;
				return;
			case MD_RULE:
				fOut.Append("<hr />\n");
				break;
			case MD_TABLE:
				fOut.Append("<table>\n");
				break;
			case MD_TABLE_HEAD:
				fOut.Append("<thead>\n");
				break;
			case MD_TABLE_BODY:
				fOut.Append("<tbody>\n");
				break;
			case MD_TABLE_ROW:
				fOut.Append("<tr>\n");
				break;
			case MD_TABLE_CELL:
				fOut.Append(info.header ? "<th" : "<td");
				if (info.align == MD_ALIGN_LEFT)
					fOut.Append(" align=\"left\"");
				else if (info.align == MD_ALIGN_CENTER)
					fOut.Append(" align=\"center\"");
				else if (info.align == MD_ALIGN_RIGHT)
					fOut.Append(" align=\"right\"");
				fOut.Append('>');
				break;
		}
		_FlushTask();
	}

	virtual void EndBlock(md_block_type type, const md_block_info& info)
	{
		switch (type) {
			case MD_PARAGRAPH:
				if (info.tight)
					fPendingNewline = true;
				else
					fOut.Append("</p>\n");
				break;
			case MD_HEADING:
				fOut.Append("</h");
				fOut.AppendInt(info.level);
				fOut.Append(">\n");
				if (fInHeading && fTitle.Length() > 0)
					fHaveTitle = true;
				else if (fInHeading)
					fTitle.Clear();
				fInHeading = false;
				break;
			case MD_CODE_BLOCK:
				fOut.Append("</code></pre>\n");
				break;
			case MD_QUOTE:
				fOut.Append("</blockquote>\n");
				break;
			case MD_LIST:
				fOut.Append(info.ordered ? "</ol>\n" : "</ul>\n");
				break;
			case MD_LIST_ITEM:
				_FlushTask();
				fOut.Append("</li>\n");
				fItemOpen = false;
				fPendingNewline = false;
				break;
			case MD_RULE:
				break;
			case MD_TABLE:
				fOut.Append("</table>\n");
				break;
			case MD_TABLE_HEAD:
				fOut.Append("</thead>\n");
				break;
			case MD_TABLE_BODY:
				fOut.Append("</tbody>\n");
				break;
			case MD_TABLE_ROW:
				fOut.Append("</tr>\n");
				break;
			case MD_TABLE_CELL:
				fOut.Append(info.header ? "</th>\n" : "</td>\n");
				break;
		}
	}

	virtual void Text(const char* text, size_t length)
	{
		append_escaped(fOut, text, length);
		if (fInHeading)
			fTitle.Append(text, length);
	}

	virtual void BeginSpan(md_span_type type, const char* url,
		size_t urlLength, const char* title, size_t titleLength)
	{
		switch (type) {
			case MD_EMPHASIS:
				fOut.Append("<em>");
				break;
			case MD_STRONG:
				fOut.Append("<strong>");
				break;
			case MD_CODE:
				fOut.Append("<code>");
				break;
			case MD_LINK:
				fOut.Append("<a href=\"");
				if (!is_unsafe_url(url, urlLength, false))
					append_url(fOut, url, urlLength);
				fOut.Append('"');
				if (titleLength > 0) {
					fOut.Append(" title=\"");
					append_escaped(fOut, title, titleLength);
					fOut.Append('"');
				}
				fOut.Append('>');
				break;
		}
	}

	virtual void EndSpan(md_span_type type)
	{
		switch (type) {
			case MD_EMPHASIS:
				fOut.Append("</em>");
				break;
			case MD_STRONG:
				fOut.Append("</strong>");
				break;
			case MD_CODE:
				fOut.Append("</code>");
				break;
			case MD_LINK:
				fOut.Append("</a>");
				break;
		}
	}

	virtual void Image(const char* source, size_t sourceLength,
		const char* alt, size_t altLength, const char* title,
		size_t titleLength)
	{
		MdBuffer rewritten;
		if (fOptions.imageHook != NULL
			&& fOptions.imageHook(source, sourceLength, rewritten,
				fOptions.imageCookie)) {
			source = rewritten.String();
			sourceLength = rewritten.Length();
		}

		fOut.Append("<img src=\"");
		if (!is_unsafe_url(source, sourceLength, true))
			append_url(fOut, source, sourceLength);
		fOut.Append("\" alt=\"");
		append_escaped(fOut, alt, altLength);
		fOut.Append('"');
		if (titleLength > 0) {
			fOut.Append(" title=\"");
			append_escaped(fOut, title, titleLength);
			fOut.Append('"');
		}
		fOut.Append(" />");

		if (fInHeading)
			fTitle.Append(alt, altLength);
	}

	virtual void LineBreak(bool hard)
	{
		fOut.Append(hard ? "<br />\n" : "\n");
		if (fInHeading)
			fTitle.Append(' ');
	}

private:
	// A task item's checkbox goes inside its first paragraph, so a loose
	// item reads "<li>\n<p><input ...> text</p>".
	void _FlushTask()
	{
		if (fPendingTask == MD_TASK_NONE)
			return;
		fOut.Append(fPendingTask == MD_TASK_DONE
			? "<input type=\"checkbox\" checked=\"\" disabled=\"\" /> "
			: "<input type=\"checkbox\" disabled=\"\" /> ");
		fPendingTask = MD_TASK_NONE;
	}

	MdBuffer&					fOut;
	const md_html_options&		fOptions;
	bool						fItemOpen;
	bool						fPendingNewline;
	int							fPendingTask;
	bool						fInHeading;
	bool						fHaveTitle;
	MdBuffer					fTitle;
};


}	// namespace


void
md_html_options_init(md_html_options& options)
{
	options.standalone = false;
	options.fallbackTitle = NULL;
	options.language = NULL;
	options.imageHook = NULL;
	options.imageCookie = NULL;
}


void
md_render_html(const char* text, size_t length,
	const md_html_options& options, MdBuffer& html)
{
	if (!options.standalone) {
		HtmlRenderer renderer(html, options);
		md_parse(text, length, renderer);
		return;
	}

	MdBuffer body;
	HtmlRenderer renderer(body, options);
	md_parse(text, length, renderer);

	html.Append("<!DOCTYPE html>\n<html");
	if (options.language != NULL && options.language[0] != '\0') {
		html.Append(" lang=\"");
		append_escaped(html, options.language, strlen(options.language));
		html.Append('"');
	}
	html.Append(">\n<head>\n<meta charset=\"utf-8\" />\n"
		"<meta name=\"viewport\" content=\"width=device-width, "
		"initial-scale=1\" />\n"
		"<meta name=\"generator\" content=\"R Markdown\" />\n<title>");

	const char* title = renderer.Title().String();
	size_t titleLength = renderer.Title().Length();
	if (titleLength == 0 && options.fallbackTitle != NULL) {
		title = options.fallbackTitle;
		titleLength = strlen(title);
	}
	append_escaped(html, title, titleLength);

	html.Append("</title>\n<style>\n");
	html.Append(kStyleSheet);
	html.Append("</style>\n</head>\n<body>\n<main>\n");
	html.Append(body.String(), body.Length());
	html.Append("</main>\n</body>\n</html>\n");
}


// GitHub's rule: lower case, a hyphen for each space, punctuation and
// symbols dropped, letters and digits of every script kept. Case is only
// folded for ASCII and Latin-1, which covers what people type in anchors.
void
md_heading_anchor(const char* text, size_t length, MdBuffer& out)
{
	out.Clear();
	const unsigned char* p = (const unsigned char*)text;
	size_t i = 0;
	while (i < length) {
		unsigned int c = p[i];
		size_t start = i;
		int extra = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
		if (c >= 0x80 && extra == 0) {
			i++;
			continue;
		}
		if (extra > 0)
			c &= 0x3f >> extra;
		i++;
		for (int k = 0; k < extra && i < length; k++, i++)
			c = (c << 6) | (p[i] & 0x3f);

		if (c < 0x80) {
			if (c >= 'A' && c <= 'Z')
				out.Append((char)(c + 32));
			else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
				|| c == '-' || c == '_') {
				out.Append((char)c);
			} else if (c == ' ' || c == '\t')
				out.Append('-');
			continue;
		}
		if (c >= 0xc0 && c <= 0xde && c != 0xd7) {
			c += 0x20;
			out.Append((char)(0xc0 | (c >> 6)));
			out.Append((char)(0x80 | (c & 0x3f)));
			continue;
		}
		bool punctuation = (c >= 0xa0 && c <= 0xbf && c != 0xaa && c != 0xb5
				&& c != 0xba)
			|| c == 0xd7 || c == 0xf7
			|| (c >= 0x2000 && c <= 0x206f)		// general punctuation
			|| (c >= 0x3000 && c <= 0x303f && (c < 0x3005 || c > 0x3007))
			|| (c >= 0xff01 && c <= 0xff0f) || (c >= 0xff1a && c <= 0xff20)
			|| (c >= 0xff3b && c <= 0xff40) || (c >= 0xff5b && c <= 0xff65);
		if (c == 0x3000)
			out.Append('-');
		else if (!punctuation)
			out.Append(text + start, i - start);
	}
}


const char*
md_guess_language(const char* text, size_t length)
{
	const unsigned char* bytes = (const unsigned char*)text;
	size_t hangul = 0;
	size_t kana = 0;
	size_t han = 0;

	// Every character in question takes three bytes in UTF-8.
	for (size_t i = 0; i + 2 < length; i++) {
		if ((bytes[i] & 0xf0) != 0xe0 || (bytes[i + 1] & 0xc0) != 0x80
			|| (bytes[i + 2] & 0xc0) != 0x80) {
			continue;
		}
		unsigned long code = ((unsigned long)(bytes[i] & 0x0f) << 12)
			| ((unsigned long)(bytes[i + 1] & 0x3f) << 6)
			| (bytes[i + 2] & 0x3f);
		i += 2;

		if ((code >= 0xac00 && code <= 0xd7a3)
			|| (code >= 0x1100 && code <= 0x11ff)
			|| (code >= 0x3130 && code <= 0x318f)) {
			hangul++;
		} else if (code >= 0x3040 && code <= 0x30ff)
			kana++;
		else if (code >= 0x4e00 && code <= 0x9fff)
			han++;
	}

	if (hangul > 0 && hangul >= kana)
		return "ko";
	if (kana > 0)
		return "ja";
	if (han > 0)
		return "zh";
	return NULL;
}


bool
md_is_table_start(const char* header, size_t headerLength,
	const char* delimiter, size_t delimiterLength)
{
	return table_start(make_line(header, (int)headerLength),
		make_line(delimiter, (int)delimiterLength));
}


// #pragma mark - image helpers


void
md_base64(const void* data, size_t length, MdBuffer& out)
{
	static const char* const kAlphabet
		= "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	const unsigned char* bytes = (const unsigned char*)data;

	char quad[4];
	size_t i = 0;
	for (; i + 3 <= length; i += 3) {
		unsigned long group = ((unsigned long)bytes[i] << 16)
			| ((unsigned long)bytes[i + 1] << 8) | bytes[i + 2];
		quad[0] = kAlphabet[(group >> 18) & 63];
		quad[1] = kAlphabet[(group >> 12) & 63];
		quad[2] = kAlphabet[(group >> 6) & 63];
		quad[3] = kAlphabet[group & 63];
		out.Append(quad, 4);
	}

	size_t rest = length - i;
	if (rest > 0) {
		unsigned long group = (unsigned long)bytes[i] << 16;
		if (rest == 2)
			group |= (unsigned long)bytes[i + 1] << 8;
		quad[0] = kAlphabet[(group >> 18) & 63];
		quad[1] = kAlphabet[(group >> 12) & 63];
		quad[2] = rest == 2 ? kAlphabet[(group >> 6) & 63] : '=';
		quad[3] = '=';
		out.Append(quad, 4);
	}
}


const char*
md_image_mime_type(const void* data, size_t length, const char* name)
{
	const unsigned char* b = (const unsigned char*)data;
	if (b != NULL) {
		if (length >= 8 && memcmp(b, "\x89PNG\r\n\x1a\n", 8) == 0)
			return "image/png";
		if (length >= 3 && b[0] == 0xff && b[1] == 0xd8 && b[2] == 0xff)
			return "image/jpeg";
		if (length >= 6 && (memcmp(b, "GIF87a", 6) == 0
				|| memcmp(b, "GIF89a", 6) == 0)) {
			return "image/gif";
		}
		if (length >= 12 && memcmp(b, "RIFF", 4) == 0
			&& memcmp(b + 8, "WEBP", 4) == 0) {
			return "image/webp";
		}
		if (length >= 12 && memcmp(b + 4, "ftypavif", 8) == 0)
			return "image/avif";
		if (length >= 2 && b[0] == 'B' && b[1] == 'M')
			return "image/bmp";
		if (length >= 4 && memcmp(b, "\0\0\1\0", 4) == 0)
			return "image/x-icon";
	}

	if (name == NULL)
		return NULL;
	const char* dot = strrchr(name, '.');
	if (dot == NULL)
		return NULL;

	static const char* const kExtensions[][2] = {
		{ ".png", "image/png" }, { ".jpg", "image/jpeg" },
		{ ".jpeg", "image/jpeg" }, { ".gif", "image/gif" },
		{ ".webp", "image/webp" }, { ".svg", "image/svg+xml" },
		{ ".avif", "image/avif" }, { ".bmp", "image/bmp" },
		{ ".ico", "image/x-icon" }
	};
	size_t dotLength = strlen(dot);
	for (size_t i = 0; i < sizeof(kExtensions) / sizeof(kExtensions[0]); i++) {
		if (has_prefix_nocase(dot, dotLength, kExtensions[i][0])
			&& dotLength == strlen(kExtensions[i][0])) {
			return kExtensions[i][1];
		}
	}
	return NULL;
}


static int
scheme_length(const char* url, size_t length)
{
	if (length == 0 || !isalpha((unsigned char)url[0]))
		return 0;
	size_t i = 1;
	while (i < length && (isalnum((unsigned char)url[i]) || url[i] == '+'
			|| url[i] == '-' || url[i] == '.')) {
		i++;
	}
	// One letter is a drive, not a scheme; nobody here has one, but a
	// "c:" would otherwise turn a path remote.
	if (i < 2 || i >= length || url[i] != ':')
		return 0;
	return (int)i;
}


bool
md_url_is_remote(const char* url, size_t length)
{
	if (length >= 2 && url[0] == '/' && url[1] == '/')
		return true;
	int scheme = scheme_length(url, length);
	return scheme > 0 && !has_prefix_nocase(url, length, "file:");
}


bool
md_url_to_path(const char* url, size_t length, MdBuffer& path)
{
	if (md_url_is_remote(url, length))
		return false;

	if (has_prefix_nocase(url, length, "file://")) {
		url += 7;
		length -= 7;
	} else if (has_prefix_nocase(url, length, "file:")) {
		url += 5;
		length -= 5;
	}

	for (size_t i = 0; i < length; i++) {
		char c = url[i];
		if (c == '?' || c == '#')
			break;
		if (c == '%' && i + 2 < length && isxdigit((unsigned char)url[i + 1])
			&& isxdigit((unsigned char)url[i + 2])) {
			char hex[3] = { url[i + 1], url[i + 2], '\0' };
			path.Append((char)strtol(hex, NULL, 16));
			i += 2;
			continue;
		}
		path.Append(c);
	}
	return path.Length() > 0;
}


namespace {


void
split_path(const char* path, Array<Line>& parts)
{
	const char* p = path;
	while (*p != '\0') {
		while (*p == '/')
			p++;
		if (*p == '\0')
			break;
		const char* start = p;
		while (*p != '\0' && *p != '/')
			p++;
		int length = (int)(p - start);

		if (length == 1 && start[0] == '.')
			continue;
		if (length == 2 && start[0] == '.' && start[1] == '.') {
			if (parts.Count() > 0)
				parts.SetCount(parts.Count() - 1);
			continue;
		}
		parts.Add(make_line(start, length));
	}
}


}	// namespace


void
md_join_path(const char* directory, const char* path, MdBuffer& out)
{
	Array<Line> parts;
	if (path[0] != '/' && directory != NULL)
		split_path(directory, parts);
	split_path(path, parts);

	if (parts.Count() == 0)
		out.Append('/');
	for (int i = 0; i < parts.Count(); i++) {
		out.Append('/');
		out.Append(parts[i].text, parts[i].length);
	}
}


void
md_relative_path(const char* directory, const char* target, MdBuffer& out)
{
	Array<Line> from;
	Array<Line> to;
	split_path(directory, from);
	split_path(target, to);

	int common = 0;
	while (common < from.Count() && common < to.Count()
		&& from[common].length == to[common].length
		&& memcmp(from[common].text, to[common].text, from[common].length)
			== 0) {
		common++;
	}

	for (int i = common; i < from.Count(); i++)
		out.Append("../");
	for (int i = common; i < to.Count(); i++) {
		if (i > common)
			out.Append('/');
		out.Append(to[i].text, to[i].length);
	}
	if (out.Length() == 0)
		out.Append('.');
}
