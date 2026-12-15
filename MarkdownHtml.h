/*
 * MarkdownHtml -- the Markdown parser behind R Markdown's preview and HTML
 * export, kept free of the Haiku kits so it can be tested on any host.
 *
 * The parser walks the document once and reports what it finds to an
 * MdRenderer: blocks (paragraphs, headings, code, quotes, lists, tables,
 * rules) and, inside them, inline text with its spans. md_render_html() is
 * one such renderer; the app's preview window is another.
 *
 * It follows CommonMark where the editor styles the same syntax, plus the
 * GitHub tables and task lists. Raw HTML is shown as text, never passed
 * through, so an exported page contains only what the parser wrote.
 *
 * Plain C++98 with no library beyond the C runtime: it also builds with the
 * gcc 2.95 of a 32-bit Haiku.
 *
 * Distributed under the terms of the MIT License.
 */
#ifndef MARKDOWN_HTML_H
#define MARKDOWN_HTML_H

#include <stddef.h>


// A growable byte string. The parser and the renderers build everything in
// these rather than in std::string, which gcc 2.95's library lacks in a
// usable form.
class MdBuffer {
public:
							MdBuffer();
							~MdBuffer();

			void			Append(const char* data, size_t length);
			void			Append(const char* string);
			void			Append(char c);
			void			AppendInt(long value);
			void			Truncate(size_t length);
			void			Clear() { Truncate(0); }

			// Always NUL-terminated, also when empty.
			const char*		String() const;
			size_t			Length() const { return fLength; }

			// Hands the storage over to the caller, who frees it with free().
			char*			Detach();

private:
							MdBuffer(const MdBuffer&);
			MdBuffer&		operator=(const MdBuffer&);

			bool			_Reserve(size_t length);

			char*			fData;
			size_t			fLength;
			size_t			fCapacity;
};


enum md_block_type {
	MD_PARAGRAPH = 0,
	MD_HEADING,
	MD_CODE_BLOCK,
	MD_QUOTE,
	MD_LIST,
	MD_LIST_ITEM,
	MD_RULE,
	MD_TABLE,
	MD_TABLE_HEAD,
	MD_TABLE_BODY,
	MD_TABLE_ROW,
	MD_TABLE_CELL
};

enum md_span_type {
	MD_EMPHASIS = 0,
	MD_STRONG,
	MD_CODE,
	MD_LINK
};

enum md_align {
	MD_ALIGN_NONE = 0,
	MD_ALIGN_LEFT,
	MD_ALIGN_CENTER,
	MD_ALIGN_RIGHT
};

enum md_task {
	MD_TASK_NONE = 0,
	MD_TASK_OPEN,
	MD_TASK_DONE
};


struct md_block_info {
	int				level;			// heading level 1-6; list nesting from 1
	bool			ordered;		// list
	int				start;			// ordered list's first number
	bool			tight;			// paragraph inside a tight list item
	int				task;			// list item, an md_task
	const char*		info;			// code block's language, may be empty
	size_t			infoLength;
	bool			header;			// table cell in the header row
	int				align;			// table cell, an md_align
	int				columns;		// table
};


class MdRenderer {
public:
	virtual					~MdRenderer();

	virtual	void			BeginBlock(md_block_type type,
								const md_block_info& info) = 0;
	virtual	void			EndBlock(md_block_type type,
								const md_block_info& info) = 0;

	// Literal text, never escaped: the renderer escapes for its own format.
	// A code block's content arrives here too, newlines included.
	virtual	void			Text(const char* text, size_t length) = 0;

	// url and title are set for MD_LINK only.
	virtual	void			BeginSpan(md_span_type type, const char* url,
								size_t urlLength, const char* title,
								size_t titleLength) = 0;
	virtual	void			EndSpan(md_span_type type) = 0;

	virtual	void			Image(const char* source, size_t sourceLength,
								const char* alt, size_t altLength,
								const char* title, size_t titleLength) = 0;

	// A line break inside a paragraph: hard when the source asked for one
	// (two trailing spaces or a backslash), soft otherwise.
	virtual	void			LineBreak(bool hard) = 0;
};


void md_parse(const char* text, size_t length, MdRenderer& renderer);


// Lets the caller rewrite an image's source before it is written into the
// page: to embed it as a data: URI, or to make a relative path relative to
// wherever the page is saved. Return false to keep the source as written.
typedef bool (*md_image_hook)(const char* source, size_t length,
	MdBuffer& url, void* cookie);

struct md_html_options {
	// A whole page with <head> and the style sheet, or just the body's
	// content.
	bool			standalone;
	// <title>: the first heading's text, or this when there is none.
	const char*		fallbackTitle;
	// <html lang="...">, left out when NULL.
	const char*		language;
	md_image_hook	imageHook;
	void*			imageCookie;
};

void md_html_options_init(md_html_options& options);
void md_render_html(const char* text, size_t length,
	const md_html_options& options, MdBuffer& html);

// "ko", "ja" or "zh" when the text is mostly in that script, else NULL. The
// page's lang attribute decides which CJK glyph forms a browser picks.
const char* md_guess_language(const char* text, size_t length);

// The anchor GitHub gives a heading with this text, as in "#getting-started"
// (without the '#'). Duplicates are for the caller to number.
void md_heading_anchor(const char* text, size_t length, MdBuffer& out);

// Whether a header line and the line after it open a GitHub table; the
// editor uses this to style the same rows the export turns into a table.
bool md_is_table_start(const char* header, size_t headerLength,
	const char* delimiter, size_t delimiterLength);


// Helpers for the image hook. They are here, not in the app, so the tests
// cover them.

void md_base64(const void* data, size_t length, MdBuffer& out);

// The MIME type from the file's first bytes, then from its name; NULL when
// neither says it is an image a browser shows.
const char* md_image_mime_type(const void* data, size_t length,
	const char* name);

// True for anything with a scheme other than file:, and for "//host/...".
bool md_url_is_remote(const char* url, size_t length);

// Turns an image source into a file path: drops "file://", a query and a
// fragment, and decodes %XX escapes. False for remote URLs.
bool md_url_to_path(const char* url, size_t length, MdBuffer& path);

// Joins a relative path onto an absolute directory and resolves "." and
// "..". An absolute path is only normalized.
void md_join_path(const char* directory, const char* path, MdBuffer& out);

// The path to target as seen from directory; both absolute and normalized.
void md_relative_path(const char* directory, const char* target,
	MdBuffer& out);

#endif	// MARKDOWN_HTML_H
