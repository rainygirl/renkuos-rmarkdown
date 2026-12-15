/*
 * R Markdown -- a Markdown editor that styles the text in place.
 *
 * The document stays plain Markdown: the syntax characters are never hidden
 * or rewritten, they are just dimmed, while what they mark up is styled. So
 * a heading looks like a heading and **bold** looks bold, but the file on
 * disk is exactly what you typed and the caret can always reach every
 * character.
 *
 * Styling is applied as one text_run_array covering the whole document
 * rather than a call per span. BTextView relays out on every styling call, so
 * the per-span approach costs a full relayout per run and is unusable on slow
 * hardware; building the runs first and setting them once is a single pass.
 * The pass itself is deferred until typing pauses.
 *
 * The preview window and the HTML export share one parser, MarkdownHtml.cpp,
 * which knows nothing about Haiku and is tested on its own (tests/run.sh).
 * Images are decoded by the Translation Kit on a thread of their own, so a
 * large photo never holds up typing.
 *
 * Distributed under the terms of the MIT License.
 */

#include <Alert.h>
#include <Input.h>
#include <Autolock.h>
#include <Bitmap.h>
#include <Deskbar.h>
#include <Directory.h>
#include <Application.h>
#include <Entry.h>
#include <File.h>
#include <FilePanel.h>
#include <FindDirectory.h>
#include <List.h>
#include <LocaleRoster.h>
#include <Looper.h>
#include <Menu.h>
#include <MenuBar.h>
#include <MenuItem.h>
#include <MessageRunner.h>
#include <NodeInfo.h>
#include <Path.h>
#include <Roster.h>
#include <Screen.h>
#include <ScrollBar.h>
#include <ScrollView.h>
#include <String.h>
#include <StringView.h>
#include <TextView.h>
#include <TranslationUtils.h>
#include <Window.h>

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "MarkdownHtml.h"
#include "PdfExport.h"


static const char* const kAppSignature = "application/x-vnd.RMarkdown";

static const uint32 kMsgNew			= 'new ';
static const uint32 kMsgOpen		= 'open';
static const uint32 kMsgSave		= 'save';
static const uint32 kMsgSaveAs		= 'svas';
static const uint32 kMsgRestyle		= 'rstl';
static const uint32 kMsgBigger		= 'big+';
static const uint32 kMsgSmaller		= 'sml-';
static const uint32 kMsgLanguage	= 'lang';
static const uint32 kMsgTheme		= 'thme';

// Export and preview. kMsgExportHtmlTo also takes a "path" string instead
// of the save panel's "directory" and "name", so it can be scripted:
//   hey "R Markdown" 'xhto' of Window 0 with path=/boot/home/notes.html
static const uint32 kMsgExportHtml		= 'xhtm';
static const uint32 kMsgExportHtmlTo	= 'xhto';
static const uint32 kMsgEmbedImages		= 'xemb';
static const uint32 kMsgExportPdf		= 'xpdf';
static const uint32 kMsgExportPdfTo		= 'xpdt';
static const uint32 kMsgTogglePreview	= 'pvtg';
static const uint32 kMsgPreviewBrowser	= 'pvbr';
static const uint32 kMsgPreviewUpdate	= 'pvup';
static const uint32 kMsgPreviewScroll	= 'pvsc';
static const uint32 kMsgPreviewClosed	= 'pvcl';
static const uint32 kMsgEditorScrolled	= 'edsc';
static const uint32 kMsgLoadImage		= 'ldim';
static const uint32 kMsgImageLoaded		= 'imld';

// Long enough that a burst of typing produces one pass instead of one per
// keystroke, short enough that the styling still feels immediate.
static const bigtime_t kRestyleDelay = 180000;

static const float kMinFontSize = 8.0f;
static const float kMaxFontSize = 28.0f;

// The editor shows image links with a thumbnail in a strip on the right,
// next to the line, rather than inside the text: the text has to stay
// exactly what is in the file.
static const int32 kThumbWidth = 64;
static const int32 kThumbHeight = 48;
static const float kGutterWidth = 84.0f;

// Above this an image is not decoded for a thumbnail or embedded in a page.
static const off_t kMaxImageFileSize = 32 * 1024 * 1024;

// Set once the application starts quitting, so the preview window, which
// otherwise only hides when closed, lets itself be closed.
static bool sQuitting = false;


// #pragma mark - strings


enum string_id {
	kStrFile = 0, kStrNew, kStrOpen, kStrSave, kStrSaveAs, kStrQuit,
	kStrView, kStrBigger, kStrSmaller, kStrDark,
	kStrLanguage, kStrEnglish, kStrKorean,
	kStrUntitled, kStrOpenPanel, kStrSavePanel,
	kStrCannotOpen, kStrCannotSave, kStrModified, kStrStatusFmt,
	kStrExportHtml, kStrEmbedImages, kStrExportPanel, kStrCannotExport,
	kStrPreview, kStrPreviewBrowser, kStrImage, kStrImageMissing,
	kStrExportPdf, kStrExportPdfPanel,
	kStringCount
};

static const char* const kStringsEn[kStringCount] = {
	"File", "New", "Open" B_UTF8_ELLIPSIS, "Save", "Save as" B_UTF8_ELLIPSIS,
	"Quit",
	"View", "Larger text", "Smaller text", "Dark mode",
	"Language", "English", "Korean",
	"Untitled", "Open Markdown file", "Save Markdown file",
	"Could not open: ", "Could not save: ", " (modified)",
	"%s%s   %" B_PRId32 " words   %" B_PRId32 " characters",
	"Export as HTML" B_UTF8_ELLIPSIS, "Embed images in HTML",
	"Export as HTML", "Could not export: ",
	"Preview", "Preview in browser", "image", "not found",
	"Export as PDF" B_UTF8_ELLIPSIS, "Export as PDF"
};

static const char* const kStringsKo[kStringCount] = {
	"파일", "새 문서", "열기...", "저장", "다른 이름으로 저장...", "끝내기",
	"보기", "글자 크게", "글자 작게", "다크 모드",
	"언어", "English", "한국어",
	"제목 없음", "마크다운 파일 열기", "마크다운 파일 저장",
	"열 수 없습니다: ", "저장할 수 없습니다: ", " (수정됨)",
	"%s%s   단어 %" B_PRId32 "개   글자 %" B_PRId32 "자",
	"HTML로 내보내기...", "HTML에 이미지 포함",
	"HTML로 내보내기", "내보낼 수 없습니다: ",
	"미리 보기", "브라우저에서 미리 보기", "이미지", "찾을 수 없음",
	"PDF로 내보내기...", "PDF로 내보내기"
};

static const char* const* sStrings = kStringsEn;

static inline const char*
T(string_id id)
{
	return sStrings[id];
}


// #pragma mark - styles


enum style_id {
	kStyleBody = 0,
	kStyleMarker,
	kStyleHeading1,
	kStyleHeading2,
	kStyleHeading3,
	kStyleBold,
	kStyleItalic,
	kStyleBoldItalic,
	kStyleCode,
	kStyleQuote,
	kStyleLink,
	kStyleBullet,
	kStyleImage,
	// Table rows are set in the fixed font, so that a table typed with its
	// columns lined up stays lined up.
	kStyleTable,
	kStyleTableMarker,
	kStyleTableBold,
	kStyleTableItalic,
	kStyleTableLink,
	// East Asian wide characters in a table row: the fixed font at the size
	// that makes one exactly two columns wide (see build_styles), so a
	// table lined up by counting columns stays lined up.
	kStyleTableWide,
	kStyleTableWideBold,
	// Emphasis and markers inside a heading, at the heading's size: italic
	// (bold, as headings are) and the dimmed marker colour.
	kStyleHeading1Italic,
	kStyleHeading2Italic,
	kStyleHeading3Italic,
	kStyleHeading1Marker,
	kStyleHeading2Marker,
	kStyleHeading3Marker,
	kStyleCount
};


struct style_def {
	BFont		font;
	rgb_color	color;
};

static style_def sStyles[kStyleCount];
static float sBaseSize = 12.0f;
static bool sDark = false;
static bool sEmbedImages = false;
static rgb_color sPaper = { 255, 255, 255, 255 };


struct palette {
	rgb_color	ink;
	rgb_color	dim;
	rgb_color	code;
	rgb_color	quote;
	rgb_color	link;
	rgb_color	bullet;
	rgb_color	paper;
};


static rgb_color
color_of(uint8 red, uint8 green, uint8 blue)
{
	rgb_color color;
	color.red = red;
	color.green = green;
	color.blue = blue;
	color.alpha = 255;
	return color;
}


// Two palettes rather than one tinted both ways: the dim colour has to stay
// legible against its own background, and simply inverting the light theme
// makes the syntax characters vanish into a dark page.
static palette
palette_for(bool dark)
{
	palette colors;
	if (dark) {
		colors.ink = color_of(214, 211, 205);
		colors.dim = color_of(112, 109, 104);
		colors.code = color_of(224, 110, 110);
		colors.quote = color_of(150, 147, 141);
		colors.link = color_of(110, 165, 225);
		colors.bullet = color_of(140, 137, 131);
		colors.paper = color_of(27, 27, 28);
	} else {
		colors.ink = color_of(55, 53, 47);
		colors.dim = color_of(178, 174, 166);
		colors.code = color_of(190, 60, 60);
		colors.quote = color_of(110, 108, 102);
		colors.link = color_of(45, 105, 175);
		colors.bullet = color_of(130, 128, 122);
		colors.paper = color_of(255, 255, 255);
	}
	return colors;
}


// Rebuilt whenever the base size changes. Everything is derived from the
// user's plain and fixed fonts, so the editor follows the system's font
// choice instead of hardcoding a family.
static void
build_styles()
{
	BFont plain(be_plain_font);
	plain.SetSize(sBaseSize);

	BFont fixed(be_fixed_font);
	fixed.SetSize(sBaseSize);

	palette colors = palette_for(sDark);
	sPaper = colors.paper;

	sStyles[kStyleBody].font = plain;
	sStyles[kStyleBody].color = colors.ink;

	// The syntax characters stay visible but step back, which is what keeps
	// the document readable without pretending it is not Markdown.
	sStyles[kStyleMarker].font = plain;
	sStyles[kStyleMarker].color = colors.dim;

	BFont heading(plain);
	heading.SetFace(B_BOLD_FACE);

	heading.SetSize(sBaseSize * 1.7f);
	sStyles[kStyleHeading1].font = heading;
	sStyles[kStyleHeading1].color = colors.ink;

	heading.SetSize(sBaseSize * 1.4f);
	sStyles[kStyleHeading2].font = heading;
	sStyles[kStyleHeading2].color = colors.ink;

	heading.SetSize(sBaseSize * 1.18f);
	sStyles[kStyleHeading3].font = heading;
	sStyles[kStyleHeading3].color = colors.ink;

	BFont bold(plain);
	bold.SetFace(B_BOLD_FACE);
	sStyles[kStyleBold].font = bold;
	sStyles[kStyleBold].color = colors.ink;

	BFont italic(plain);
	italic.SetFace(B_ITALIC_FACE);
	sStyles[kStyleItalic].font = italic;
	sStyles[kStyleItalic].color = colors.ink;

	BFont boldItalic(plain);
	boldItalic.SetFace(B_BOLD_FACE | B_ITALIC_FACE);
	sStyles[kStyleBoldItalic].font = boldItalic;
	sStyles[kStyleBoldItalic].color = colors.ink;

	sStyles[kStyleCode].font = fixed;
	sStyles[kStyleCode].color = colors.code;

	sStyles[kStyleQuote].font = italic;
	sStyles[kStyleQuote].color = colors.quote;

	sStyles[kStyleLink].font = plain;
	sStyles[kStyleLink].color = colors.link;

	sStyles[kStyleBullet].font = bold;
	sStyles[kStyleBullet].color = colors.bullet;

	sStyles[kStyleImage].font = italic;
	sStyles[kStyleImage].color = colors.link;

	sStyles[kStyleTable].font = fixed;
	sStyles[kStyleTable].color = colors.ink;

	sStyles[kStyleTableMarker].font = fixed;
	sStyles[kStyleTableMarker].color = colors.dim;

	BFont fixedBold(fixed);
	fixedBold.SetFace(B_BOLD_FACE);
	sStyles[kStyleTableBold].font = fixedBold;
	sStyles[kStyleTableBold].color = colors.ink;

	BFont fixedItalic(fixed);
	fixedItalic.SetFace(B_ITALIC_FACE);
	sStyles[kStyleTableItalic].font = fixedItalic;
	sStyles[kStyleTableItalic].color = colors.ink;

	sStyles[kStyleTableLink].font = fixed;
	sStyles[kStyleTableLink].color = colors.link;

	// The fixed font's CJK glyphs come from a fallback font and are not two
	// of its columns wide (1em against 2 x 0.6em in Noto Sans Mono); scaled
	// by the measured ratio they are.
	BFont wide(fixed);
	float column = fixed.StringWidth("M");
	float glyph = fixed.StringWidth("\xea\xb0\x80");	// U+AC00 HANGUL GA
	if (column > 0 && glyph > 0)
		wide.SetSize(fixed.Size() * 2.0f * column / glyph);
	sStyles[kStyleTableWide].font = wide;
	sStyles[kStyleTableWide].color = colors.ink;
	BFont wideBold(wide);
	wideBold.SetFace(B_BOLD_FACE);
	sStyles[kStyleTableWideBold].font = wideBold;
	sStyles[kStyleTableWideBold].color = colors.ink;

	static const float kHeadingSizes[3] = { 1.7f, 1.4f, 1.18f };
	for (int32 level = 0; level < 3; level++) {
		BFont italicHeading(plain);
		italicHeading.SetFace(B_BOLD_FACE | B_ITALIC_FACE);
		italicHeading.SetSize(sBaseSize * kHeadingSizes[level]);
		sStyles[kStyleHeading1Italic + level].font = italicHeading;
		sStyles[kStyleHeading1Italic + level].color = colors.ink;
		BFont markerHeading(plain);
		markerHeading.SetFace(B_BOLD_FACE);
		markerHeading.SetSize(sBaseSize * kHeadingSizes[level]);
		sStyles[kStyleHeading1Marker + level].font = markerHeading;
		sStyles[kStyleHeading1Marker + level].color = colors.dim;
	}
}


// Theme and text size are remembered: a user who picks dark once should not
// have to pick it again, and the size is a readability setting rather than a
// per-document one.
static status_t
settings_path(BPath& path, bool create)
{
	status_t status = find_directory(B_USER_SETTINGS_DIRECTORY, &path, create);
	if (status != B_OK)
		return status;

	status = path.Append("RMarkdown");
	if (status != B_OK)
		return status;

	if (create) {
		status = create_directory(path.Path(), 0755);
		if (status != B_OK)
			return status;
	}

	return path.Append("settings");
}


static void
load_settings()
{
	BPath path;
	if (settings_path(path, false) != B_OK)
		return;

	BFile file(path.Path(), B_READ_ONLY);
	if (file.InitCheck() != B_OK)
		return;

	BMessage saved;
	if (saved.Unflatten(&file) != B_OK)
		return;

	bool dark = sDark;
	if (saved.FindBool("dark", &dark) == B_OK)
		sDark = dark;

	float size = sBaseSize;
	if (saved.FindFloat("size", &size) == B_OK
		&& size >= kMinFontSize && size <= kMaxFontSize) {
		sBaseSize = size;
	}

	bool embed = sEmbedImages;
	if (saved.FindBool("embed images", &embed) == B_OK)
		sEmbedImages = embed;
}


static void
save_settings()
{
	BPath path;
	if (settings_path(path, true) != B_OK)
		return;

	BMessage saved;
	saved.AddBool("dark", sDark);
	saved.AddFloat("size", sBaseSize);
	saved.AddBool("embed images", sEmbedImages);

	BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (file.InitCheck() != B_OK)
		return;

	saved.Flatten(&file);
}


// #pragma mark - images


// Turns an image source as written in the document into a file path:
// relative ones are taken from the document's folder. False for remote
// images, and for relative ones in a document that has no folder yet.
static bool
resolve_image(const char* source, const BString& directory, BString& path)
{
	MdBuffer raw;
	if (!md_url_to_path(source, strlen(source), raw))
		return false;

	MdBuffer joined;
	if (raw.String()[0] == '/')
		md_join_path(NULL, raw.String(), joined);
	else if (directory.Length() > 0)
		md_join_path(directory.String(), raw.String(), joined);
	else
		return false;

	path = joined.String();
	return true;
}


// Shrinks to fit maxWidth x maxHeight by averaging the source pixels under
// each target pixel. Done on the raw bits rather than through a view, so it
// needs no app_server round trip on the loader thread.
static BBitmap*
scale_bitmap(const BBitmap* source, int32 maxWidth, int32 maxHeight)
{
	BRect bounds = source->Bounds();
	int32 width = bounds.IntegerWidth() + 1;
	int32 height = bounds.IntegerHeight() + 1;
	if (width <= 0 || height <= 0)
		return NULL;

	const BBitmap* rgba = source;
	BBitmap* converted = NULL;
	color_space space = source->ColorSpace();
	if (space != B_RGB32 && space != B_RGBA32) {
		converted = new BBitmap(bounds, B_RGBA32);
		if (converted->InitCheck() != B_OK
			|| converted->ImportBits(source) != B_OK) {
			delete converted;
			return NULL;
		}
		rgba = converted;
		space = B_RGBA32;
	}
	bool alpha = space == B_RGBA32;

	float scale = 1.0f;
	if (width > maxWidth)
		scale = (float)maxWidth / width;
	if (height * scale > maxHeight)
		scale = (float)maxHeight / height;
	int32 outWidth = (int32)(width * scale + 0.5f);
	int32 outHeight = (int32)(height * scale + 0.5f);
	if (outWidth < 1)
		outWidth = 1;
	if (outHeight < 1)
		outHeight = 1;

	BBitmap* result = new BBitmap(BRect(0, 0, outWidth - 1, outHeight - 1),
		B_RGBA32);
	if (result->InitCheck() != B_OK) {
		delete result;
		delete converted;
		return NULL;
	}

	const uint8* in = (const uint8*)rgba->Bits();
	int32 inRow = rgba->BytesPerRow();
	uint8* out = (uint8*)result->Bits();
	int32 outRow = result->BytesPerRow();

	for (int32 y = 0; y < outHeight; y++) {
		int32 y0 = y * height / outHeight;
		int32 y1 = (y + 1) * height / outHeight;
		if (y1 <= y0)
			y1 = y0 + 1;
		for (int32 x = 0; x < outWidth; x++) {
			int32 x0 = x * width / outWidth;
			int32 x1 = (x + 1) * width / outWidth;
			if (x1 <= x0)
				x1 = x0 + 1;

			uint32 blue = 0, green = 0, red = 0, opacity = 0, count = 0;
			for (int32 sy = y0; sy < y1; sy++) {
				const uint8* pixel = in + sy * inRow + x0 * 4;
				for (int32 sx = x0; sx < x1; sx++, pixel += 4) {
					blue += pixel[0];
					green += pixel[1];
					red += pixel[2];
					opacity += alpha ? pixel[3] : 255;
					count++;
				}
			}

			uint8* target = out + y * outRow + x * 4;
			target[0] = (uint8)(blue / count);
			target[1] = (uint8)(green / count);
			target[2] = (uint8)(red / count);
			target[3] = (uint8)(opacity / count);
		}
	}

	delete converted;
	return result;
}


// Decodes images through the Translation Kit on its own thread and sends
// back a scaled copy. One request per image and size: the caches below make
// sure of that, so typing next to an image link does not queue it again.
class ImageLoader : public BLooper {
public:
	ImageLoader()
		:
		BLooper("image loader", B_LOW_PRIORITY)
	{
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what != kMsgLoadImage) {
			BLooper::MessageReceived(message);
			return;
		}

		const char* path = NULL;
		int32 maxWidth = 0;
		int32 maxHeight = 0;
		BMessenger reply;
		if (message->FindString("path", &path) != B_OK
			|| message->FindInt32("max width", &maxWidth) != B_OK
			|| message->FindInt32("max height", &maxHeight) != B_OK
			|| message->FindMessenger("reply", &reply) != B_OK) {
			return;
		}

		BMessage result(kMsgImageLoaded);
		result.AddString("path", path);
		result.AddInt32("max width", maxWidth);
		result.AddInt32("max height", maxHeight);

		BBitmap* thumbnail = NULL;
		struct stat st;
		if (stat(path, &st) == 0 && S_ISREG(st.st_mode)
			&& st.st_size <= kMaxImageFileSize) {
			BBitmap* full = BTranslationUtils::GetBitmapFile(path);
			if (full != NULL && full->IsValid()) {
				BRect bounds = full->Bounds();
				result.AddInt32("width", bounds.IntegerWidth() + 1);
				result.AddInt32("height", bounds.IntegerHeight() + 1);
				thumbnail = scale_bitmap(full, maxWidth, maxHeight);
			}
			delete full;
		}
		if (thumbnail != NULL)
			result.AddPointer("bitmap", thumbnail);

		// The bitmap belongs to whoever receives this; if nobody does, it is
		// ours to free.
		if (reply.SendMessage(&result) != B_OK)
			delete thumbnail;
	}
};

static BMessenger sImageLoader;


struct thumbnail {
	BString		path;
	int32		maxWidth;
	int32		maxHeight;
	BBitmap*	bitmap;
	int32		width;			// of the image itself
	int32		height;
	bool		pending;
	bool		failed;
	time_t		modified;
};


class ThumbnailCache {
public:
	~ThumbnailCache()
	{
		for (int32 i = 0; i < fItems.CountItems(); i++) {
			thumbnail* item = (thumbnail*)fItems.ItemAt(i);
			delete item->bitmap;
			delete item;
		}
	}

	thumbnail* Find(const char* path, int32 maxWidth, int32 maxHeight) const
	{
		for (int32 i = 0; i < fItems.CountItems(); i++) {
			thumbnail* item = (thumbnail*)fItems.ItemAt(i);
			if (item->maxWidth == maxWidth && item->maxHeight == maxHeight
				&& item->path == path) {
				return item;
			}
		}
		return NULL;
	}

	// Returns the entry, asking the loader for the image the first time and
	// again whenever the file has changed since.
	thumbnail* Get(const char* path, int32 maxWidth, int32 maxHeight,
		BHandler* target)
	{
		thumbnail* item = Find(path, maxWidth, maxHeight);
		if (item == NULL) {
			item = new thumbnail;
			item->path = path;
			item->maxWidth = maxWidth;
			item->maxHeight = maxHeight;
			item->bitmap = NULL;
			item->width = 0;
			item->height = 0;
			item->pending = false;
			item->failed = false;
			item->modified = 0;
			fItems.AddItem(item);
		}

		struct stat st;
		if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
			delete item->bitmap;
			item->bitmap = NULL;
			item->failed = true;
			item->modified = 0;
			return item;
		}

		if (!item->pending && item->modified != st.st_mtime) {
			BMessage request(kMsgLoadImage);
			request.AddString("path", path);
			request.AddInt32("max width", maxWidth);
			request.AddInt32("max height", maxHeight);
			request.AddMessenger("reply", BMessenger(target));
			if (sImageLoader.SendMessage(&request) == B_OK) {
				item->pending = true;
				item->modified = st.st_mtime;
			}
		}
		return item;
	}

	// Takes over the bitmap in a kMsgImageLoaded reply.
	void Store(BMessage* message)
	{
		const char* path = NULL;
		int32 maxWidth = 0;
		int32 maxHeight = 0;
		BBitmap* bitmap = NULL;
		message->FindString("path", &path);
		message->FindInt32("max width", &maxWidth);
		message->FindInt32("max height", &maxHeight);
		message->FindPointer("bitmap", (void**)&bitmap);

		thumbnail* item = path != NULL ? Find(path, maxWidth, maxHeight) : NULL;
		if (item == NULL) {
			delete bitmap;
			return;
		}

		delete item->bitmap;
		item->bitmap = bitmap;
		item->failed = bitmap == NULL;
		item->pending = false;
		if (message->FindInt32("width", &item->width) != B_OK)
			item->width = 0;
		if (message->FindInt32("height", &item->height) != B_OK)
			item->height = 0;
	}

private:
	BList	fItems;
};


struct image_ref {
	int32		offset;		// of the '!' in the text
	BString		source;		// as written
	BString		path;		// resolved file, empty for remote images
};


static void
free_image_refs(BList& list)
{
	for (int32 i = 0; i < list.CountItems(); i++)
		delete (image_ref*)list.ItemAt(i);
	list.MakeEmpty();
}


// #pragma mark - parser


static uint8
table_style(uint8 style)
{
	switch (style) {
		case kStyleMarker:
		case kStyleBullet:
			return kStyleTableMarker;
		case kStyleBold:
		case kStyleBoldItalic:
			return kStyleTableBold;
		case kStyleItalic:
			return kStyleTableItalic;
		case kStyleLink:
		case kStyleImage:
			return kStyleTableLink;
		case kStyleCode:
			return kStyleCode;
		default:
			return kStyleTable;
	}
}


// The code point of the UTF-8 character at text[i]; its length in *length.
static uint32
utf8_char(const char* text, int32 i, int32 end, int32* length)
{
	uint8 c = (uint8)text[i];
	int32 n = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
	if (i + n > end)
		n = end - i;
	uint32 code = n == 1 ? c : n == 2 ? (c & 0x1f) : n == 3 ? (c & 0x0f) : (c & 0x07);
	for (int32 k = 1; k < n; k++)
		code = (code << 6) | ((uint8)text[i + k] & 0x3f);
	*length = n < 1 ? 1 : n;
	return code;
}


// East Asian Wide and Fullwidth characters (Unicode's EastAsianWidth W and
// F, the common blocks): two columns in a terminal, and in a table row here.
static bool
is_wide_char(uint32 c)
{
	return (c >= 0x1100 && c <= 0x115f) || (c >= 0x2e80 && c <= 0x303e)
		|| (c >= 0x3041 && c <= 0x33ff) || (c >= 0x3400 && c <= 0x4dbf)
		|| (c >= 0x4e00 && c <= 0x9fff) || (c >= 0xa000 && c <= 0xa4cf)
		|| (c >= 0xa960 && c <= 0xa97f) || (c >= 0xac00 && c <= 0xd7a3)
		|| (c >= 0xf900 && c <= 0xfaff) || (c >= 0xfe30 && c <= 0xfe4f)
		|| (c >= 0xff00 && c <= 0xff60) || (c >= 0xffe0 && c <= 0xffe6)
		|| (c >= 0x20000 && c <= 0x3fffd);
}


// A heading's own style for what style_inline found inside it.
static uint8
heading_inline_style(uint8 style, uint8 heading)
{
	int32 level = heading - kStyleHeading1;
	switch (style) {
		case kStyleItalic:
		case kStyleBoldItalic:
			return kStyleHeading1Italic + level;
		case kStyleMarker:
		case kStyleBullet:
			return kStyleHeading1Marker + level;
		case kStyleCode:
		case kStyleLink:
		case kStyleImage:
			return style;
		default:
			return heading;
	}
}


// Styles the inline spans of one line from offset on: code, emphasis,
// links, images, backslash escapes. Works on the remainder of the line, so a
// bold run inside a list item or a quote is styled the same way it would be
// in a plain paragraph.
static void
style_inline(const char* text, int32 line, int32 lineLength, int32 offset,
	uint8* styles, BList* images)
{
	const char* start = text + line;

	while (offset < lineLength) {
		char c = start[offset];

		if (c == '\\' && offset + 1 < lineLength
			&& ispunct((unsigned char)start[offset + 1])) {
			styles[line + offset] = kStyleMarker;
			offset += 2;
			continue;
		}

		if (c == '`') {
			int32 close = offset + 1;
			while (close < lineLength && start[close] != '`')
				close++;
			if (close < lineLength) {
				styles[line + offset] = kStyleMarker;
				styles[line + close] = kStyleMarker;
				for (int32 i = offset + 1; i < close; i++)
					styles[line + i] = kStyleCode;
				offset = close + 1;
				continue;
			}
		} else if (c == '*' || c == '_') {
			bool doubled = offset + 1 < lineLength
				&& start[offset + 1] == c;
			int32 markerLength = doubled ? 2 : 1;
			int32 close = offset + markerLength;

			while (close < lineLength) {
				if (start[close] == c
					&& (!doubled
						|| (close + 1 < lineLength
							&& start[close + 1] == c))) {
					break;
				}
				close++;
			}

			// An unmatched marker is left as ordinary text rather than
			// styling the rest of the line on a guess.
			if (close < lineLength && close > offset + markerLength) {
				uint8 inner = doubled ? kStyleBold : kStyleItalic;
				for (int32 i = 0; i < markerLength; i++) {
					styles[line + offset + i] = kStyleMarker;
					styles[line + close + i] = kStyleMarker;
				}
				for (int32 i = offset + markerLength; i < close; i++) {
					if (styles[line + i] == kStyleBody
						|| styles[line + i] == kStyleQuote) {
						styles[line + i] = inner;
					} else if (styles[line + i] == kStyleBold
						|| styles[line + i] == kStyleItalic) {
						styles[line + i] = kStyleBoldItalic;
					}
				}
				offset = close + markerLength;
				continue;
			}
		} else if (c == '[' || (c == '!' && offset + 1 < lineLength
				&& start[offset + 1] == '[')) {
			bool image = c == '!';
			int32 open = image ? offset + 1 : offset;
			int32 close = open + 1;
			while (close < lineLength && start[close] != ']')
				close++;
			if (close + 1 < lineLength && start[close + 1] == '(') {
				int32 paren = close + 2;
				while (paren < lineLength && start[paren] != ')')
					paren++;
				if (paren < lineLength) {
					for (int32 i = offset; i <= open; i++)
						styles[line + i] = kStyleMarker;
					for (int32 i = open + 1; i < close; i++)
						styles[line + i] = image ? kStyleImage : kStyleLink;
					for (int32 i = close; i <= paren; i++)
						styles[line + i] = kStyleMarker;

					if (image && images != NULL) {
						// The source is the destination up to a title, if
						// any, without the optional angle brackets.
						int32 from = close + 2;
						while (from < paren && isspace(start[from]))
							from++;
						int32 to = from;
						if (to < paren && start[to] == '<') {
							from++;
							to++;
							while (to < paren && start[to] != '>')
								to++;
						} else {
							while (to < paren && !isspace(start[to]))
								to++;
						}
						if (to > from) {
							image_ref* ref = new image_ref;
							ref->offset = line + offset;
							ref->source.SetTo(start + from, to - from);
							images->AddItem(ref);
						}
					}
					offset = paren + 1;
					continue;
				}
			}
		}

		offset++;
	}
}


// Whether a line is ordinary paragraph text, the only kind a setext
// underline turns into a heading.
static bool
is_plain_line(const char* start, int32 length)
{
	int32 indent = 0;
	while (indent < length && start[indent] == ' ')
		indent++;
	if (indent >= length || indent >= 4)
		return false;

	char c = start[indent];
	if (c == '#' || c == '>' || c == '`' || c == '~' || c == '|')
		return false;
	if ((c == '-' || c == '*' || c == '+')
		&& (indent + 1 >= length || start[indent + 1] == ' ')) {
		return false;
	}
	int32 digits = indent;
	while (digits < length && isdigit(start[digits]))
		digits++;
	if (digits > indent && digits < length
		&& (start[digits] == '.' || start[digits] == ')')) {
		return false;
	}
	if (c == '=')
		return false;
	if (c == '-' || c == '_' || c == '*') {
		// A rule such as "***" or "- - -" is not text.
		int32 count = 0;
		bool rule = true;
		for (int32 i = indent; i < length; i++) {
			if (start[i] == c)
				count++;
			else if (start[i] != ' ' && start[i] != '\t')
				rule = false;
		}
		if (rule && count >= 3)
			return false;
	}
	return true;
}


static int32
setext_level(const char* start, int32 length)
{
	int32 i = 0;
	while (i < length && i < 3 && start[i] == ' ')
		i++;
	if (i >= length || (start[i] != '=' && start[i] != '-'))
		return 0;

	char c = start[i];
	while (i < length && start[i] == c)
		i++;
	while (i < length && (start[i] == ' ' || start[i] == '\t'))
		i++;
	if (i != length)
		return 0;
	return c == '=' ? 1 : 2;
}


// Fills one style byte per character. Working on a flat array and compressing
// it afterwards keeps the rules independent of each other: a block rule can
// paint a whole line and an inline rule can overwrite part of it without
// either having to know about run boundaries.
static void
parse_markdown(const char* text, int32 length, uint8* styles, BList* images)
{
	memset(styles, kStyleBody, length);

	bool inFence = false;
	char fenceChar = '`';
	int32 fenceLength = 3;
	bool inTable = false;
	int32 tableRow = 0;
	bool underline = false;
	int32 line = 0;

	while (line < length) {
		int32 end = line;
		while (end < length && text[end] != '\n')
			end++;

		int32 lineLength = end - line;
		const char* start = text + line;

		bool hasNext = end < length;
		int32 next = end + 1;
		int32 nextEnd = next;
		while (nextEnd < length && text[nextEnd] != '\n')
			nextEnd++;

		int32 indent = 0;
		while (indent < lineLength && indent < 3 && start[indent] == ' ')
			indent++;
		const char* body = start + indent;
		int32 bodyLength = lineLength - indent;

		// Fenced code, with ``` or ~~~. The fences are markers; everything
		// between two fences is code regardless of what it contains.
		if (inFence) {
			int32 run = 0;
			while (run < bodyLength && body[run] == fenceChar)
				run++;
			int32 rest = run;
			while (rest < bodyLength && isspace(body[rest]))
				rest++;
			if (run >= fenceLength && rest == bodyLength) {
				memset(styles + line, kStyleMarker, lineLength);
				inFence = false;
			} else
				memset(styles + line, kStyleCode, lineLength);
			line = end + 1;
			continue;
		}
		if (bodyLength >= 3 && (body[0] == '`' || body[0] == '~')) {
			int32 run = 0;
			while (run < bodyLength && body[run] == body[0])
				run++;
			if (run >= 3) {
				memset(styles + line, kStyleMarker, lineLength);
				inFence = true;
				fenceChar = body[0];
				fenceLength = run;
				line = end + 1;
				continue;
			}
		}

		// The "===" or "---" under a setext heading.
		if (underline) {
			memset(styles + line, kStyleMarker, lineLength);
			underline = false;
			line = end + 1;
			continue;
		}

		// GitHub tables: the header, the |---|:---:| row, then rows up to a
		// blank line. Pipes and the delimiter row are markers.
		// A heading, quote or list item is never a table's header, as in
		// the export.
		if (!inTable && hasNext
			&& (is_plain_line(start, lineLength)
				|| (bodyLength > 0 && body[0] == '|'))
			&& md_is_table_start(start, lineLength, text + next,
				nextEnd - next)) {
			inTable = true;
			tableRow = 0;
		}
		if (inTable) {
			bool blank = true;
			for (int32 i = 0; i < lineLength; i++) {
				if (!isspace(start[i]))
					blank = false;
			}
			if (blank) {
				inTable = false;
				line = end + 1;
				continue;
			}

			if (tableRow == 1)
				memset(styles + line, kStyleTableMarker, lineLength);
			else {
				style_inline(text, line, lineLength, 0, styles, images);
				for (int32 i = 0; i < lineLength; i++) {
					uint8 style = table_style(styles[line + i]);
					if (start[i] == '|' && (i == 0 || start[i - 1] != '\\')
						&& style != kStyleCode) {
						style = kStyleTableMarker;
					}
					styles[line + i] = style;
				}
				for (int32 i = 0; i < lineLength;) {
					int32 size;
					uint32 c = utf8_char(start, i, lineLength, &size);
					if (is_wide_char(c)) {
						uint8 wide = styles[line + i] == kStyleTableBold
							? kStyleTableWideBold : kStyleTableWide;
						memset(styles + line + i, wide, size);
					}
					i += size;
				}
			}
			tableRow++;
			line = end + 1;
			continue;
		}

		// Setext heading: a line of text underlined by the next one.
		if (hasNext && is_plain_line(start, lineLength)) {
			int32 level = setext_level(text + next, nextEnd - next);
			if (level != 0) {
				uint8 heading = level == 1 ? kStyleHeading1 : kStyleHeading2;
				style_inline(text, line, lineLength, 0, styles, images);
				for (int32 i = 0; i < lineLength; i++)
					styles[line + i] = heading_inline_style(styles[line + i], heading);
				underline = true;
				line = end + 1;
				continue;
			}
		}

		int32 offset = 0;

		// Heading.
		if (lineLength > 0 && start[0] == '#') {
			int32 hashes = 0;
			while (hashes < lineLength && start[hashes] == '#')
				hashes++;
			if (hashes <= 6 && hashes < lineLength && start[hashes] == ' ') {
				uint8 headingStyle = kStyleHeading1;
				if (hashes == 2)
					headingStyle = kStyleHeading2;
				else if (hashes >= 3)
					headingStyle = kStyleHeading3;

				memset(styles + line, kStyleMarker, hashes + 1);
				// A closing sequence ("## Title ##") is a marker too: a run
				// of '#' at the end, after a space, then only spaces.
				int32 contentEnd = lineLength;
				while (contentEnd > hashes + 1 && start[contentEnd - 1] == ' ')
					contentEnd--;
				int32 close = contentEnd;
				while (close > hashes + 1 && start[close - 1] == '#')
					close--;
				if (close < contentEnd
					&& (close == hashes + 1 || start[close - 1] == ' ')) {
					int32 markerStart = close;
					while (markerStart > hashes + 1 && start[markerStart - 1] == ' ')
						markerStart--;
					memset(styles + line + markerStart, kStyleMarker,
						lineLength - markerStart);
					contentEnd = markerStart;
				}
				// Emphasis, code and links inside the heading text.
				style_inline(text, line, contentEnd, hashes + 1, styles, images);
				for (int32 i = hashes + 1; i < contentEnd; i++) {
					styles[line + i] = heading_inline_style(styles[line + i],
						headingStyle);
				}
				line = end + 1;
				continue;
			}
		}

		// Horizontal rule.
		if (lineLength >= 3) {
			char rule = start[0];
			if (rule == '-' || rule == '*' || rule == '_') {
				bool uniform = true;
				for (int32 i = 0; i < lineLength; i++) {
					if (start[i] != rule && start[i] != ' ') {
						uniform = false;
						break;
					}
				}
				if (uniform) {
					memset(styles + line, kStyleMarker, lineLength);
					line = end + 1;
					continue;
				}
			}
		}

		// Block quote.
		if (lineLength > 0 && start[0] == '>') {
			int32 marker = 1;
			if (marker < lineLength && start[marker] == ' ')
				marker++;
			memset(styles + line, kStyleMarker, marker);
			memset(styles + line + marker, kStyleQuote, lineLength - marker);
			offset = marker;
		} else {
			// List markers, bulleted and numbered.
			int32 listIndent = 0;
			while (listIndent < lineLength
				&& (start[listIndent] == ' ' || start[listIndent] == '\t')) {
				listIndent++;
			}

			if (listIndent + 1 < lineLength
				&& (start[listIndent] == '-' || start[listIndent] == '*'
					|| start[listIndent] == '+')
				&& start[listIndent + 1] == ' ') {
				styles[line + listIndent] = kStyleBullet;
				offset = listIndent + 2;
			} else {
				int32 digits = listIndent;
				while (digits < lineLength && isdigit(start[digits]))
					digits++;
				if (digits > listIndent && digits + 1 < lineLength
					&& (start[digits] == '.' || start[digits] == ')')
					&& start[digits + 1] == ' ') {
					memset(styles + line + listIndent, kStyleBullet,
						digits - listIndent + 1);
					offset = digits + 2;
				}
			}

			// A task list box, "[ ]" or "[x]", right after the marker.
			if (offset > 0 && offset + 3 < lineLength
				&& start[offset] == '[' && start[offset + 2] == ']'
				&& (start[offset + 1] == ' ' || start[offset + 1] == 'x'
					|| start[offset + 1] == 'X')
				&& start[offset + 3] == ' ') {
				memset(styles + line + offset, kStyleBullet, 3);
				offset += 4;
			}
		}

		style_inline(text, line, lineLength, offset, styles, images);
		line = end + 1;
	}
}


// #pragma mark - scripting


// Both text views answer "get Text" (the editor's source, the preview's
// rendered text) and the editor also "get Thumbnails", one line per image
// link with what the strip shows for it, so the app can be checked from a
// shell with hey:
//   hey "R Markdown" get Text of View preview of View scroll of Window 1
// The editor's text can also be set; that goes through the same path as
// typing, so the document is marked modified and the preview follows.
static bool
is_property(BMessage* message, const char* name)
{
	int32 index;
	BMessage specifier;
	int32 what;
	const char* property = NULL;
	return message->GetCurrentSpecifier(&index, &specifier, &what, &property)
			== B_OK
		&& what == B_DIRECT_SPECIFIER && property != NULL
		&& strcmp(property, name) == 0;
}


static void
reply_string(BMessage* message, const char* value)
{
	BMessage reply(B_REPLY);
	reply.AddString("result", value);
	reply.AddInt32("error", B_OK);
	message->SendReply(&reply);
}


// #pragma mark - MarkdownView


class MarkdownView : public BTextView {
public:
							MarkdownView(BRect frame);
	virtual					~MarkdownView();

	virtual	void			InsertText(const char* text, int32 length,
								int32 offset, const text_run_array* runs);
	virtual	void			DeleteText(int32 start, int32 finish);
	virtual	void			MessageReceived(BMessage* message);
	virtual	void			Draw(BRect updateRect);
	virtual	void			ScrollTo(BPoint where);
	virtual	BHandler*		ResolveSpecifier(BMessage* message, int32 index,
								BMessage* specifier, int32 what,
								const char* property);

			void			Restyle();
			void			ScheduleRestyle();
			void			LoadText(const char* text);
			void			SetChangeTarget(BHandler* target)
								{ fTarget = target; }
			void			SetDirectory(const char* directory);

private:
			void			_SetImages(BList& images);
			void			_SetGutter(bool gutter);
			void			_InvalidateGutter();

			BHandler*		fTarget;
			bool			fSuppress;
			// True between B_INPUT_METHOD_STARTED and _STOPPED.
			bool			fComposing;

			BList			fImages;
			ThumbnailCache	fThumbnails;
			BString			fDirectory;
			bool			fGutter;
};


MarkdownView::MarkdownView(BRect frame)
	:
	BTextView(frame, "markdown", BRect(0, 0, frame.Width() - 16,
		frame.Height()), B_FOLLOW_ALL, B_WILL_DRAW | B_NAVIGABLE | B_FRAME_EVENTS),
	fTarget(NULL),
	fSuppress(false),
	fComposing(false),
	fGutter(false)
{
	SetStylable(true);
	SetWordWrap(true);
	SetInsets(12, 10, 12, 10);
}


MarkdownView::~MarkdownView()
{
	free_image_refs(fImages);
}


void
MarkdownView::InsertText(const char* text, int32 length, int32 offset,
	const text_run_array* runs)
{
	BTextView::InsertText(text, length, offset, runs);
	if (!fSuppress) {
		ScheduleRestyle();
		// Redrawing an edited line wipes the whole width, thumbnails too.
		_InvalidateGutter();
	}
}


void
MarkdownView::DeleteText(int32 start, int32 finish)
{
	BTextView::DeleteText(start, finish);
	if (!fSuppress) {
		ScheduleRestyle();
		_InvalidateGutter();
	}
}


// Replacing the whole document is not an edit, so it must not schedule the
// deferred pass -- that pass is what marks the document modified, and opening
// a file would have flagged it dirty before the user had touched anything.
void
MarkdownView::LoadText(const char* text)
{
	fSuppress = true;
	BTextView::SetText(text);
	fSuppress = false;
	Restyle();
}


void
MarkdownView::SetDirectory(const char* directory)
{
	fDirectory = directory;
}


// Restyling replaces the run array for the whole document, and BTextView
// keeps the half-finished syllable of an input method as inline text with a
// style of its own. Rewriting every style underneath it destroys that state:
// with a Korean keyboard the composing character was dropped or frozen on
// whichever keystroke happened to fall after the restyle timer, which reads
// as "Korean does not work" rather than as a styling bug.
//
// The pass is held back until the input method says it has finished, then run
// once.
void
MarkdownView::MessageReceived(BMessage* message)
{
	if (message->what == B_SET_PROPERTY && is_property(message, "Text")) {
		const char* value = NULL;
		BMessage reply(B_REPLY);
		if (message->FindString("data", &value) == B_OK) {
			Delete(0, TextLength());
			Insert(0, value, strlen(value));
			reply.AddInt32("error", B_OK);
		} else
			reply.AddInt32("error", B_BAD_VALUE);
		message->SendReply(&reply);
		return;
	}

	if (message->what == B_GET_PROPERTY) {
		if (is_property(message, "Text")) {
			reply_string(message, Text());
			return;
		}
		if (is_property(message, "Thumbnails")) {
			BString list;
			for (int32 i = 0; i < fImages.CountItems(); i++) {
				image_ref* ref = (image_ref*)fImages.ItemAt(i);
				list << ref->source << ": ";
				thumbnail* item = ref->path.Length() > 0
					? fThumbnails.Find(ref->path.String(), kThumbWidth,
						kThumbHeight) : NULL;
				if (item == NULL)
					list << "remote";
				else if (item->pending)
					list << "loading";
				else if (item->failed)
					list << "missing";
				else if (item->bitmap != NULL) {
					list << item->width << "x" << item->height << " shown "
						<< (int32)(item->bitmap->Bounds().Width() + 1) << "x"
						<< (int32)(item->bitmap->Bounds().Height() + 1);
				}
				list << "\n";
			}
			reply_string(message, list.String());
			return;
		}
	}

	if (message->what == kMsgImageLoaded) {
		fThumbnails.Store(message);
		_InvalidateGutter();
		return;
	}

	if (message->what == B_INPUT_METHOD_EVENT) {
		int32 opcode = 0;
		if (message->FindInt32("be:opcode", &opcode) == B_OK) {
			if (opcode == B_INPUT_METHOD_STARTED)
				fComposing = true;
			else if (opcode == B_INPUT_METHOD_STOPPED) {
				fComposing = false;
				ScheduleRestyle();
			}
		}
	}

	BTextView::MessageReceived(message);
}


void
MarkdownView::ScrollTo(BPoint where)
{
	BTextView::ScrollTo(where);
	if (fTarget != NULL && fTarget->Looper() != NULL)
		BMessenger(fTarget).SendMessage(kMsgEditorScrolled);
}


BHandler*
MarkdownView::ResolveSpecifier(BMessage* message, int32 index,
	BMessage* specifier, int32 what, const char* property)
{
	if (strcmp(property, "Text") == 0 || strcmp(property, "Thumbnails") == 0)
		return this;
	return BTextView::ResolveSpecifier(message, index, specifier, what,
		property);
}


void
MarkdownView::ScheduleRestyle()
{
	if (fComposing)
		return;

	if (fTarget != NULL && fTarget->Looper() != NULL)
		BMessenger(fTarget).SendMessage(kMsgRestyle);
}


void
MarkdownView::Restyle()
{
	int32 length = TextLength();
	BList images;

	if (length > 0) {
		const char* text = Text();
		uint8* styles = (uint8*)malloc(length);
		if (styles == NULL)
			return;

		parse_markdown(text, length, styles, &images);

		// Compress to runs. BTextView wants strictly increasing offsets, so
		// identical neighbours have to be merged before the array is built.
		int32 runCount = 1;
		for (int32 i = 1; i < length; i++) {
			if (styles[i] != styles[i - 1])
				runCount++;
		}

		int32 size = 0;
		text_run_array* runs = BTextView::AllocRunArray(runCount, &size);
		if (runs == NULL) {
			free(styles);
			free_image_refs(images);
			return;
		}

		int32 index = 0;
		runs->runs[0].offset = 0;
		runs->runs[0].font = sStyles[styles[0]].font;
		runs->runs[0].color = sStyles[styles[0]].color;

		for (int32 i = 1; i < length; i++) {
			if (styles[i] == styles[i - 1])
				continue;
			index++;
			runs->runs[index].offset = i;
			runs->runs[index].font = sStyles[styles[i]].font;
			runs->runs[index].color = sStyles[styles[i]].color;
		}
		runs->count = index + 1;

		// SetRunArray re-enters InsertText on some paths; without this the
		// styling pass would schedule another styling pass forever.
		fSuppress = true;
		SetRunArray(0, length, runs);
		fSuppress = false;

		BTextView::FreeRunArray(runs);
		free(styles);
	}

	_SetImages(images);
}


void
MarkdownView::_SetImages(BList& images)
{
	free_image_refs(fImages);
	fImages.AddList(&images);
	images.MakeEmpty();

	for (int32 i = 0; i < fImages.CountItems(); i++) {
		image_ref* ref = (image_ref*)fImages.ItemAt(i);
		if (resolve_image(ref->source.String(), fDirectory, ref->path)) {
			fThumbnails.Get(ref->path.String(), kThumbWidth, kThumbHeight,
				this);
		}
	}

	_SetGutter(fImages.CountItems() > 0);
	_InvalidateGutter();
}


// The strip is only there while the document has images; adding it rewraps
// the text, which is why it is not simply always there.
void
MarkdownView::_SetGutter(bool gutter)
{
	if (gutter == fGutter)
		return;
	fGutter = gutter;

	// SetInsets() alone only takes effect at the next relayout, and a view
	// outside the layout system gets none; SetTextRect() rewraps now, from
	// the insets just set.
	float right = 12 + (gutter ? kGutterWidth : 0);
	SetInsets(12, 10, right, 10);
	BRect rect = Bounds().OffsetToCopy(B_ORIGIN);
	rect.left += 12;
	rect.top += 10;
	rect.right -= right;
	rect.bottom -= 10;
	SetTextRect(rect);
	Invalidate();
}


void
MarkdownView::_InvalidateGutter()
{
	if (!fGutter || Window() == NULL)
		return;

	BRect bounds = Bounds();
	bounds.left = bounds.right - kGutterWidth - 4;
	Invalidate(bounds);
}


void
MarkdownView::Draw(BRect updateRect)
{
	BTextView::Draw(updateRect);
	if (!fGutter)
		return;

	PushState();

	BFont small(be_plain_font);
	small.SetSize(sBaseSize * 0.8f < 9.0f ? 9.0f : sBaseSize * 0.8f);
	small.SetFace(B_REGULAR_FACE);
	SetFont(&small);
	font_height height;
	small.GetHeight(&height);
	float labelHeight = ceilf(height.ascent + height.descent);

	float left = Bounds().right - kGutterWidth + 6;
	float nextFree = Bounds().top - 1000;

	for (int32 i = 0; i < fImages.CountItems(); i++) {
		image_ref* ref = (image_ref*)fImages.ItemAt(i);
		if (ref->path.Length() == 0 || ref->offset > TextLength())
			continue;

		thumbnail* item = fThumbnails.Find(ref->path.String(), kThumbWidth,
			kThumbHeight);
		if (item == NULL)
			continue;

		float lineHeight = 0;
		BPoint point = PointAt(ref->offset, &lineHeight);
		float top = point.y > nextFree ? point.y : nextFree;

		float bitmapHeight = 0;
		float bitmapWidth = 0;
		if (item->bitmap != NULL) {
			bitmapWidth = item->bitmap->Bounds().Width() + 1;
			bitmapHeight = item->bitmap->Bounds().Height() + 1;
		}
		float total = bitmapHeight + 2 + labelHeight;
		nextFree = top + total + 6;

		if (top > updateRect.bottom || top + total < updateRect.top)
			continue;

		if (item->bitmap != NULL) {
			SetDrawingMode(B_OP_ALPHA);
			SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
			DrawBitmap(item->bitmap,
				BPoint(left + (kThumbWidth - bitmapWidth) / 2, top));
		}

		char label[64];
		label[0] = '\0';
		if (item->failed)
			snprintf(label, sizeof(label), "%s", T(kStrImageMissing));
		else if (item->width > 0) {
			// U+00D7 MULTIPLICATION SIGN
			snprintf(label, sizeof(label), "%" B_PRId32 " \xc3\x97 %" B_PRId32,
				item->width, item->height);
		}
		if (label[0] != '\0') {
			SetDrawingMode(B_OP_OVER);
			SetHighColor(sStyles[kStyleMarker].color);
			DrawString(label,
				BPoint(left, top + bitmapHeight + 2 + height.ascent));
		}
	}

	PopState();
}


// #pragma mark - preview


// Text and style runs built up for one SetText() call.
class RunBuilder {
public:
	RunBuilder()
		:
		fRuns(NULL),
		fCount(0),
		fCapacity(0)
	{
	}

	~RunBuilder()
	{
		delete[] fRuns;
	}

	void Append(const char* text, int32 length, const BFont& font,
		rgb_color color)
	{
		if (length <= 0)
			return;

		int32 offset = fText.Length();
		fText.Append(text, length);

		if (fCount > 0) {
			run& last = fRuns[fCount - 1];
			if (last.font == font && last.color.red == color.red
				&& last.color.green == color.green
				&& last.color.blue == color.blue) {
				return;
			}
		}

		if (fCount == fCapacity) {
			int32 capacity = fCapacity > 0 ? fCapacity * 2 : 32;
			run* runs = new run[capacity];
			for (int32 i = 0; i < fCount; i++)
				runs[i] = fRuns[i];
			delete[] fRuns;
			fRuns = runs;
			fCapacity = capacity;
		}
		fRuns[fCount].offset = offset;
		fRuns[fCount].font = font;
		fRuns[fCount].color = color;
		fCount++;
	}

	// Appends another builder's text with its styles.
	void Append(const RunBuilder& other)
	{
		for (int32 i = 0; i < other.fCount; i++) {
			int32 start = other.fRuns[i].offset;
			int32 end = i + 1 < other.fCount
				? other.fRuns[i + 1].offset : other.fText.Length();
			Append(other.fText.String() + start, end - start,
				other.fRuns[i].font, other.fRuns[i].color);
		}
	}

	float Width() const
	{
		float width = 0;
		for (int32 i = 0; i < fCount; i++) {
			int32 start = fRuns[i].offset;
			int32 end = i + 1 < fCount ? fRuns[i + 1].offset : fText.Length();
			width += fRuns[i].font.StringWidth(fText.String() + start,
				end - start);
		}
		return width;
	}

	const BString& Text() const { return fText; }

	text_run_array* RunArray() const
	{
		int32 size = 0;
		text_run_array* runs = BTextView::AllocRunArray(
			fCount > 0 ? fCount : 1, &size);
		if (runs == NULL)
			return NULL;
		for (int32 i = 0; i < fCount; i++) {
			runs->runs[i].offset = fRuns[i].offset;
			runs->runs[i].font = fRuns[i].font;
			runs->runs[i].color = fRuns[i].color;
		}
		if (fCount == 0) {
			runs->runs[0].offset = 0;
			runs->runs[0].font = *be_plain_font;
			runs->runs[0].color = color_of(0, 0, 0);
		}
		runs->count = fCount > 0 ? fCount : 1;
		return runs;
	}

private:
	struct run {
		int32		offset;
		BFont		font;
		rgb_color	color;
	};

	BString		fText;
	run*		fRuns;
	int32		fCount;
	int32		fCapacity;
};


enum {
	kObjectRule = 0,
	kObjectImage
};

// Something the preview draws itself over a placeholder character: a rule
// across the page, or an image on a line made as tall as the image.
struct preview_object {
	int32		offset;
	int32		kind;
	float		width;		// rule: 0 for the whole line
	BString		path;
	int32		maxWidth;
	int32		maxHeight;
};


struct table_cell {
	RunBuilder*	text;
	int32		align;
};


// Lays the document out as styled text for the preview's BTextView.
// BTextView has no paragraph indents, tables or pictures, so lists and
// quotes are indented with spaces, table columns are lined up by measuring
// the cells, and images and rules are drawn by the view over placeholders.
class PreviewRenderer : public MdRenderer {
public:
	PreviewRenderer(RunBuilder& out, BList& objects, ThumbnailCache& cache,
		BHandler* target, const BString& directory, const palette& colors,
		float size, int32 imageWidth)
		:
		fOut(out),
		fObjects(objects),
		fCache(cache),
		fTarget(target),
		fDirectory(directory),
		fColors(colors),
		fSize(size),
		fImageWidth(imageWidth),
		fHeading(0),
		fQuote(0),
		fCodeBlock(false),
		fBold(0),
		fItalic(0),
		fCode(0),
		fLink(0),
		fListDepth(0),
		fItemStarted(false),
		fAtLineStart(true),
		fInTable(false),
		fTableHeader(false),
		fCell(NULL)
	{
		fPlain = *be_plain_font;
		fPlain.SetSize(size);
		fPlain.SetFace(B_REGULAR_FACE);
		fFixed = *be_fixed_font;
		fFixed.SetSize(size);
		fFixed.SetFace(B_REGULAR_FACE);
	}

	~PreviewRenderer()
	{
		_ClearTable();
	}

	virtual void BeginBlock(md_block_type type, const md_block_info& info)
	{
		switch (type) {
			case MD_LIST:
				if (fItemStarted) {
					_Newlines(1);
					fItemStarted = false;
				} else
					_Newlines(_Gap());
				if (fListDepth < kMaxLists) {
					fLists[fListDepth].ordered = info.ordered;
					fLists[fListDepth].number = info.start;
					fLists[fListDepth].tight = info.tight;
				}
				fListDepth++;
				return;

			case MD_LIST_ITEM:
			{
				int32 top = fListDepth - 1;
				bool tight = top < kMaxLists ? fLists[top].tight : true;
				if (fItemStarted)
					fItemStarted = false;
				_Newlines(tight ? 1 : 2);

				BString marker;
				_Indent(marker, fQuote + fListDepth - 1);
				if (top < kMaxLists && fLists[top].ordered) {
					marker << fLists[top].number++ << ". ";
				} else
					marker << "\xe2\x80\xa2 ";	// U+2022 BULLET
				if (info.task == MD_TASK_OPEN)
					marker << "[ ] ";
				else if (info.task == MD_TASK_DONE)
					marker << "[x] ";

				BFont font(fPlain);
				fOut.Append(marker.String(), marker.Length(), font,
					fColors.bullet);
				fAtLineStart = false;
				fItemStarted = true;
				return;
			}

			default:
				break;
		}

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
					break;
				case MD_TABLE_CELL:
				{
					BList* row = (BList*)fRows.LastItem();
					table_cell* cell = new table_cell;
					cell->text = new RunBuilder;
					cell->align = info.align;
					if (row != NULL)
						row->AddItem(cell);
					fCell = cell->text;
					break;
				}
				default:
					break;
			}
			return;
		}

		if (fItemStarted)
			fItemStarted = false;
		else
			_Newlines(_Gap());

		switch (type) {
			case MD_HEADING:
				fHeading = info.level;
				break;
			case MD_CODE_BLOCK:
				fCodeBlock = true;
				break;
			case MD_QUOTE:
				fQuote++;
				break;
			case MD_RULE:
			{
				_Prefix();
				preview_object* rule = new preview_object;
				rule->offset = fOut.Text().Length();
				rule->kind = kObjectRule;
				rule->width = 0;
				rule->maxWidth = rule->maxHeight = 0;
				fObjects.AddItem(rule);
				fOut.Append(" ", 1, fPlain, fColors.ink);
				break;
			}
			case MD_TABLE:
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
			case MD_HEADING:
				fHeading = 0;
				break;
			case MD_CODE_BLOCK:
				fCodeBlock = false;
				break;
			case MD_QUOTE:
				fQuote--;
				break;
			case MD_LIST:
				fListDepth--;
				break;
			case MD_LIST_ITEM:
				fItemStarted = false;
				break;
			case MD_TABLE_CELL:
				fCell = NULL;
				break;
			case MD_TABLE:
				_EmitTable();
				fInTable = false;
				break;
			default:
				break;
		}
	}

	virtual void Text(const char* text, size_t length)
	{
		BFont font;
		rgb_color color;
		_Style(font, color);

		if (fInTable) {
			if (fCell != NULL)
				fCell->Append(text, length, font, color);
			return;
		}

		// Code blocks arrive with their newlines; every new line needs the
		// indentation of the list or quote it sits in.
		size_t start = 0;
		for (size_t i = 0; i <= length; i++) {
			if (i < length && text[i] != '\n')
				continue;
			if (i > start) {
				_Prefix();
				fOut.Append(text + start, i - start, font, color);
			}
			if (i < length) {
				fOut.Append("\n", 1, font, color);
				fAtLineStart = true;
			}
			start = i + 1;
		}
	}

	virtual void BeginSpan(md_span_type type, const char*, size_t,
		const char*, size_t)
	{
		switch (type) {
			case MD_EMPHASIS: fItalic++; break;
			case MD_STRONG: fBold++; break;
			case MD_CODE: fCode++; break;
			case MD_LINK: fLink++; break;
		}
	}

	virtual void EndSpan(md_span_type type)
	{
		switch (type) {
			case MD_EMPHASIS: fItalic--; break;
			case MD_STRONG: fBold--; break;
			case MD_CODE: fCode--; break;
			case MD_LINK: fLink--; break;
		}
	}

	virtual void Image(const char* source, size_t sourceLength,
		const char* alt, size_t altLength, const char*, size_t)
	{
		BString sourceString(source, sourceLength);
		BString altString(alt, altLength);
		BString path;
		bool local = resolve_image(sourceString.String(), fDirectory, path);

		thumbnail* item = NULL;
		if (local && !fInTable) {
			item = fCache.Get(path.String(), fImageWidth,
				fImageWidth * 3 / 4, fTarget);
		}

		BFont font(fPlain);
		font.SetFace(B_ITALIC_FACE);

		if (item != NULL && item->bitmap != NULL) {
			// A line of its own, made as tall as the picture by a single
			// space in a font of the right size.
			if (!fAtLineStart)
				_Newlines(1);
			_Prefix();

			float imageHeight = item->bitmap->Bounds().Height() + 1;
			BFont tall(fPlain);
			tall.SetSize(100);
			font_height height;
			tall.GetHeight(&height);
			float perPoint = (height.ascent + height.descent
				+ height.leading) / 100;
			float size = (imageHeight + 8) / (perPoint > 0 ? perPoint : 1.2f);
			if (size > 2000)
				size = 2000;
			tall.SetSize(size);

			preview_object* object = new preview_object;
			object->offset = fOut.Text().Length();
			object->kind = kObjectImage;
			object->width = 0;
			object->path = path;
			object->maxWidth = fImageWidth;
			object->maxHeight = fImageWidth * 3 / 4;
			fObjects.AddItem(object);

			fOut.Append(" \n", 2, tall, fColors.ink);
			fAtLineStart = true;

			if (altLength > 0) {
				_Prefix();
				BFont caption(font);
				caption.SetSize(fSize * 0.9f);
				fOut.Append(alt, altLength, caption, fColors.quote);
				fOut.Append("\n", 1, caption, fColors.quote);
			}
			return;
		}

		// Not shown (yet): a placeholder in words.
		BString label("[");
		label << T(kStrImage);
		if (altLength > 0)
			label << ": " << altString;
		if (item != NULL && item->failed)
			label << " \xe2\x80\x94 " << T(kStrImageMissing);	// em dash
		label << "]";

		if (fInTable) {
			if (fCell != NULL)
				fCell->Append(label.String(), label.Length(), font,
					fColors.quote);
			return;
		}
		_Prefix();
		fOut.Append(label.String(), label.Length(), font, fColors.quote);
	}

	virtual void LineBreak(bool hard)
	{
		if (fInTable) {
			Text(" ", 1);
			return;
		}
		if (hard) {
			BFont font;
			rgb_color color;
			_Style(font, color);
			fOut.Append("\n", 1, font, color);
			fAtLineStart = true;
		} else
			Text(" ", 1);
	}

private:
	static const int32 kMaxLists = 16;

	struct list_state {
		bool	ordered;
		int32	number;
		bool	tight;
	};

	// Blank line between blocks, a single newline inside a tight list.
	int32 _Gap() const
	{
		if (fListDepth > 0 && fListDepth <= kMaxLists
			&& fLists[fListDepth - 1].tight) {
			return 1;
		}
		return 2;
	}

	// Ends the text with at least count newlines (none at the very start).
	void _Newlines(int32 count)
	{
		const BString& text = fOut.Text();
		if (text.Length() == 0)
			return;

		int32 have = 0;
		while (have < count && have < text.Length()
			&& text[text.Length() - 1 - have] == '\n') {
			have++;
		}
		for (; have < count; have++)
			fOut.Append("\n", 1, fPlain, fColors.ink);
		fAtLineStart = true;
	}

	void _Indent(BString& out, int32 levels)
	{
		for (int32 i = 0; i < levels; i++)
			out << "    ";
	}

	// The indentation of a line inside lists and quotes.
	void _Prefix()
	{
		if (!fAtLineStart)
			return;
		fAtLineStart = false;

		BString indent;
		_Indent(indent, fQuote + fListDepth);
		if (fCodeBlock)
			indent << "  ";
		if (indent.Length() > 0)
			fOut.Append(indent.String(), indent.Length(), fPlain, fColors.ink);
	}

	void _Style(BFont& font, rgb_color& color)
	{
		static const float kHeadingScale[6]
			= { 1.8f, 1.45f, 1.22f, 1.08f, 1.0f, 0.95f };

		bool code = fCodeBlock || fCode > 0;
		font = code ? fFixed : fPlain;
		float size = fSize;
		if (fHeading > 0 && fHeading <= 6)
			size *= kHeadingScale[fHeading - 1];
		font.SetSize(size);

		uint16 face = 0;
		if (fBold > 0 || fHeading > 0 || (fInTable && fTableHeader))
			face |= B_BOLD_FACE;
		if (fItalic > 0 || (fQuote > 0 && !code))
			face |= B_ITALIC_FACE;
		if (fLink > 0)
			face |= B_UNDERSCORE_FACE;
		font.SetFace(face != 0 ? face : (uint16)B_REGULAR_FACE);

		color = fColors.ink;
		if (fQuote > 0)
			color = fColors.quote;
		if (code)
			color = fColors.code;
		if (fLink > 0)
			color = fColors.link;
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
	}

	// Columns are lined up by measuring each cell in its own fonts and
	// padding with as many spaces as come closest to the column's edge, so
	// proportional and CJK text line up too, within a space's width.
	void _EmitTable()
	{
		int32 columns = 0;
		for (int32 r = 0; r < fRows.CountItems(); r++) {
			BList* row = (BList*)fRows.ItemAt(r);
			if (row->CountItems() > columns)
				columns = row->CountItems();
		}
		if (columns == 0) {
			_ClearTable();
			return;
		}

		float* widths = new float[columns];
		for (int32 c = 0; c < columns; c++)
			widths[c] = 0;
		for (int32 r = 0; r < fRows.CountItems(); r++) {
			BList* row = (BList*)fRows.ItemAt(r);
			for (int32 c = 0; c < row->CountItems(); c++) {
				float width = ((table_cell*)row->ItemAt(c))->text->Width();
				if (width > widths[c])
					widths[c] = width;
			}
		}

		float space = fPlain.StringWidth(" ");
		if (space <= 0)
			space = 4;
		float gap = fSize * 1.6f;
		float total = 0;
		for (int32 c = 0; c < columns; c++)
			total += widths[c] + (c > 0 ? gap : 0);

		for (int32 r = 0; r < fRows.CountItems(); r++) {
			BList* row = (BList*)fRows.ItemAt(r);
			if (r > 0)
				_Newlines(1);
			_Prefix();

			float x = 0;
			float columnStart = 0;
			for (int32 c = 0; c < row->CountItems(); c++) {
				table_cell* cell = (table_cell*)row->ItemAt(c);
				float width = cell->text->Width();
				float start = columnStart;
				if (cell->align == MD_ALIGN_RIGHT)
					start += widths[c] - width;
				else if (cell->align == MD_ALIGN_CENTER)
					start += (widths[c] - width) / 2;

				int32 spaces = (int32)((start - x) / space + 0.5f);
				if (spaces < 0)
					spaces = 0;
				if (c > 0 && spaces < 1)
					spaces = 1;
				BString padding;
				for (int32 i = 0; i < spaces; i++)
					padding << ' ';
				fOut.Append(padding.String(), padding.Length(), fPlain,
					fColors.ink);
				x += spaces * space;

				fOut.Append(*cell->text);
				x += width;
				columnStart += widths[c] + gap;
			}

			// A thin rule under the header row.
			if (r == 0 && fRows.CountItems() > 1) {
				_Newlines(1);
				_Prefix();
				preview_object* rule = new preview_object;
				rule->offset = fOut.Text().Length();
				rule->kind = kObjectRule;
				rule->width = total;
				rule->maxWidth = rule->maxHeight = 0;
				fObjects.AddItem(rule);
				BFont thin(fPlain);
				thin.SetSize(fSize * 0.5f);
				fOut.Append(" ", 1, thin, fColors.ink);
			}
		}

		delete[] widths;
		_ClearTable();
	}

	RunBuilder&			fOut;
	BList&				fObjects;
	ThumbnailCache&		fCache;
	BHandler*			fTarget;
	BString				fDirectory;
	palette				fColors;
	float				fSize;
	int32				fImageWidth;
	BFont				fPlain;
	BFont				fFixed;

	int32				fHeading;
	int32				fQuote;
	bool				fCodeBlock;
	int32				fBold;
	int32				fItalic;
	int32				fCode;
	int32				fLink;

	list_state			fLists[kMaxLists];
	int32				fListDepth;
	bool				fItemStarted;
	bool				fAtLineStart;

	bool				fInTable;
	bool				fTableHeader;
	BList				fRows;
	RunBuilder*			fCell;
};


class PreviewView : public BTextView {
public:
	PreviewView(BRect frame)
		:
		BTextView(frame, "preview", BRect(0, 0, frame.Width() - 16,
			frame.Height()),
			B_FOLLOW_ALL, B_WILL_DRAW | B_NAVIGABLE | B_FRAME_EVENTS),
		fRuleColor(color_of(178, 174, 166))
	{
		SetStylable(true);
		SetWordWrap(true);
		MakeEditable(false);
		MakeSelectable(true);
		SetInsets(16, 12, 16, 12);
	}

	virtual ~PreviewView()
	{
		_ClearObjects();
	}

	ThumbnailCache& Thumbnails() { return fThumbnails; }
	BList& Objects() { return fObjects; }

	virtual BHandler* ResolveSpecifier(BMessage* message, int32 index,
		BMessage* specifier, int32 what, const char* property)
	{
		if (strcmp(property, "Text") == 0)
			return this;
		return BTextView::ResolveSpecifier(message, index, specifier, what,
			property);
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what == B_GET_PROPERTY
			&& is_property(message, "Text")) {
			reply_string(message, Text());
			return;
		}
		BTextView::MessageReceived(message);
	}
	void SetRuleColor(rgb_color color) { fRuleColor = color; }

	void ClearObjects() { _ClearObjects(); }

	bool HasImages() const
	{
		for (int32 i = 0; i < fObjects.CountItems(); i++) {
			if (((preview_object*)fObjects.ItemAt(i))->kind == kObjectImage)
				return true;
		}
		return false;
	}

	virtual void Draw(BRect updateRect)
	{
		BTextView::Draw(updateRect);
		if (fObjects.CountItems() == 0)
			return;

		PushState();
		for (int32 i = 0; i < fObjects.CountItems(); i++) {
			preview_object* object = (preview_object*)fObjects.ItemAt(i);
			if (object->offset >= TextLength())
				continue;

			float lineHeight = 0;
			BPoint point = PointAt(object->offset, &lineHeight);
			if (point.y > updateRect.bottom
				|| point.y + lineHeight < updateRect.top) {
				continue;
			}

			if (object->kind == kObjectRule) {
				float y = floorf(point.y + lineHeight / 2) + 0.5f;
				float right = object->width > 0
					? point.x + object->width : TextRect().right;
				SetDrawingMode(B_OP_COPY);
				SetHighColor(fRuleColor);
				StrokeLine(BPoint(point.x, y), BPoint(right, y));
				continue;
			}

			thumbnail* item = fThumbnails.Find(object->path.String(),
				object->maxWidth, object->maxHeight);
			if (item == NULL || item->bitmap == NULL)
				continue;
			float height = item->bitmap->Bounds().Height() + 1;
			SetDrawingMode(B_OP_ALPHA);
			SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
			DrawBitmap(item->bitmap,
				BPoint(point.x, point.y + floorf((lineHeight - height) / 2)));
		}
		PopState();
	}

private:
	void _ClearObjects()
	{
		for (int32 i = 0; i < fObjects.CountItems(); i++)
			delete (preview_object*)fObjects.ItemAt(i);
		fObjects.MakeEmpty();
	}

	ThumbnailCache	fThumbnails;
	BList			fObjects;
	rgb_color		fRuleColor;
};


class PreviewWindow : public BWindow {
public:
	PreviewWindow(BRect frame, BMessenger editor)
		:
		BWindow(frame, "Preview", B_DOCUMENT_WINDOW,
			B_ASYNCHRONOUS_CONTROLS),
		fEditor(editor),
		fDark(false),
		fSize(12),
		fFraction(0),
		fRenderedImageWidth(0)
	{
		BRect bounds = Bounds();
		bounds.right -= B_V_SCROLL_BAR_WIDTH;
		fView = new PreviewView(bounds);
		fScroll = new BScrollView("scroll", fView, B_FOLLOW_ALL, 0, false,
			true, B_NO_BORDER);
		AddChild(fScroll);
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgPreviewUpdate:
			{
				const char* text = NULL;
				const char* directory = NULL;
				const char* title = NULL;
				if (message->FindString("text", &text) == B_OK)
					fText = text;
				if (message->FindString("directory", &directory) == B_OK)
					fDirectory = directory;
				if (message->FindString("title", &title) == B_OK)
					SetTitle(title);
				message->FindBool("dark", &fDark);
				message->FindFloat("size", &fSize);
				message->FindFloat("fraction", &fFraction);
				_Render();
				_ScrollTo(fFraction);
				break;
			}

			case kMsgPreviewScroll:
				if (message->FindFloat("fraction", &fFraction) == B_OK)
					_ScrollTo(fFraction);
				break;

			case kMsgImageLoaded:
			{
				fView->Thumbnails().Store(message);
				float fraction = _CurrentFraction();
				_Render();
				_ScrollTo(fraction);
				break;
			}

			default:
				BWindow::MessageReceived(message);
				break;
		}
	}

	virtual void FrameResized(float width, float height)
	{
		BWindow::FrameResized(width, height);
		// Images are sized to the page; anything else rewraps by itself.
		if (fView->HasImages() && _ImageWidth() != fRenderedImageWidth) {
			float fraction = _CurrentFraction();
			_Render();
			_ScrollTo(fraction);
		}
	}

	virtual bool QuitRequested()
	{
		if (sQuitting)
			return true;
		Hide();
		fEditor.SendMessage(kMsgPreviewClosed);
		return false;
	}

private:
	int32 _ImageWidth()
	{
		int32 width = (int32)(fView->TextRect().Width() - 8);
		width -= width % 80;
		if (width > 640)
			width = 640;
		if (width < 80)
			width = 80;
		return width;
	}

	void _Render()
	{
		palette colors = palette_for(fDark);
		fView->SetViewColor(colors.paper);
		fView->SetLowColor(colors.paper);
		fView->SetRuleColor(colors.dim);

		fRenderedImageWidth = _ImageWidth();

		RunBuilder out;
		fView->ClearObjects();
		PreviewRenderer renderer(out, fView->Objects(), fView->Thumbnails(),
			this, fDirectory, colors, fSize, fRenderedImageWidth);
		md_parse(fText.String(), fText.Length(), renderer);

		text_run_array* runs = out.RunArray();
		fView->SetText(out.Text().String(), runs);
		BTextView::FreeRunArray(runs);
		fView->Invalidate();
	}

	float _CurrentFraction()
	{
		BScrollBar* bar = fScroll->ScrollBar(B_VERTICAL);
		if (bar == NULL)
			return 0;
		float min, max;
		bar->GetRange(&min, &max);
		return max > 0 ? bar->Value() / max : 0;
	}

	void _ScrollTo(float fraction)
	{
		BScrollBar* bar = fScroll->ScrollBar(B_VERTICAL);
		if (bar == NULL)
			return;
		float min, max;
		bar->GetRange(&min, &max);
		bar->SetValue(fraction * max);
	}

	BMessenger		fEditor;
	PreviewView*	fView;
	BScrollView*	fScroll;
	BString			fText;
	BString			fDirectory;
	bool			fDark;
	float			fSize;
	float			fFraction;
	int32			fRenderedImageWidth;
};


// #pragma mark - HTML export


struct export_context {
	BString		documentDirectory;
	BString		exportDirectory;
	bool		embed;
	bool		absolute;	// file:// URLs, for a page in the temp folder
};


static bool
read_whole_file(const char* path, MdBuffer& data)
{
	BFile file(path, B_READ_ONLY);
	off_t size = 0;
	if (file.InitCheck() != B_OK || file.GetSize(&size) != B_OK
		|| size <= 0 || size > kMaxImageFileSize) {
		return false;
	}

	char* buffer = (char*)malloc(size);
	if (buffer == NULL)
		return false;
	ssize_t read = file.Read(buffer, size);
	if (read == size)
		data.Append(buffer, size);
	free(buffer);
	return read == size;
}


// Decides what an image's src becomes in the page; see md_image_hook.
static bool
export_image_hook(const char* source, size_t length, MdBuffer& url,
	void* cookie)
{
	export_context* context = (export_context*)cookie;

	MdBuffer path;
	if (!md_url_to_path(source, length, path))
		return false;

	bool wasAbsolute = path.String()[0] == '/';
	MdBuffer absolute;
	if (wasAbsolute)
		md_join_path(NULL, path.String(), absolute);
	else if (context->documentDirectory.Length() > 0) {
		md_join_path(context->documentDirectory.String(), path.String(),
			absolute);
	} else
		return false;

	if (context->embed) {
		MdBuffer data;
		if (read_whole_file(absolute.String(), data)) {
			const char* type = md_image_mime_type(data.String(),
				data.Length(), absolute.String());
			if (type != NULL) {
				url.Append("data:");
				url.Append(type);
				url.Append(";base64,");
				md_base64(data.String(), data.Length(), url);
				return true;
			}
		}
		// Unreadable or not an image: link it as below instead.
	}

	if (context->absolute) {
		url.Append("file://");
		url.Append(absolute.String(), absolute.Length());
		return true;
	}

	// A relative path keeps working as long as the page sits next to the
	// document; saved anywhere else it is rewritten to reach the image from
	// there.
	if (wasAbsolute
		|| context->exportDirectory == context->documentDirectory) {
		return false;
	}
	md_relative_path(context->exportDirectory.String(), absolute.String(),
		url);
	return true;
}


static BString
directory_of(const BString& path)
{
	BString directory;
	int32 slash = path.FindLast('/');
	if (slash > 0)
		directory.SetTo(path.String(), slash);
	else if (slash == 0)
		directory = "/";
	return directory;
}


// #pragma mark - EditorWindow


class EditorWindow : public BWindow {
public:
							EditorWindow();

			void			Open(const entry_ref& ref) { _Load(ref); }

	virtual	void			MessageReceived(BMessage* message);
	virtual	bool			QuitRequested();

private:
			void			_New();
			void			_Load(const entry_ref& ref);
			void			_Save(const char* path);
			void			_UpdateStatus();
			void			_ApplyLanguage(bool korean);
			void			_SetFontSize(float size);
			void			_ApplyTheme();

			BString			_DocumentName() const;
			status_t		_WriteHtml(const char* path, bool forBrowser);
			void			_ExportHtml(const char* path);
			void			_ExportPdf(const char* path);
			void			_ShowExportPanel(BFilePanel*& panel,
								uint32 what, const char* title,
								const char* extension);
			void			_PreviewInBrowser();
			void			_TogglePreview();
			void			_UpdatePreview();
			float			_ScrollFraction();
			BRect			_PreviewFrame();

			MarkdownView*	fText;
			BView*			fFooter;
			BStringView*	fStatus;
			BFilePanel*		fOpenPanel;
			BFilePanel*		fSavePanel;
			BFilePanel*		fExportPanel;
			BFilePanel*		fPdfPanel;
			BMessageRunner*	fRestyleRunner;
			PreviewWindow*	fPreview;
			bool			fPreviewShown;
			BString			fPath;
			bool			fDirty;

			BMenu*			fFileMenu;
			BMenu*			fViewMenu;
			BMenu*			fLanguageMenu;
			BMenuItem*		fNewItem;
			BMenuItem*		fOpenItem;
			BMenuItem*		fSaveItem;
			BMenuItem*		fSaveAsItem;
			BMenuItem*		fExportItem;
			BMenuItem*		fEmbedItem;
			BMenuItem*		fPdfItem;
			BMenuItem*		fQuitItem;
			BMenuItem*		fBiggerItem;
			BMenuItem*		fSmallerItem;
			BMenuItem*		fDarkItem;
			BMenuItem*		fPreviewItem;
			BMenuItem*		fBrowserItem;
			BMenuItem*		fEnglishItem;
			BMenuItem*		fKoreanItem;
};


EditorWindow::EditorWindow()
	:
	BWindow(BRect(80, 80, 900, 620), "R Markdown", B_TITLED_WINDOW,
		B_ASYNCHRONOUS_CONTROLS),
	fText(NULL),
	fStatus(NULL),
	fOpenPanel(NULL),
	fSavePanel(NULL),
	fExportPanel(NULL),
	fPdfPanel(NULL),
	fRestyleRunner(NULL),
	fPreview(NULL),
	fPreviewShown(false),
	fDirty(false)
{
	BRect bounds = Bounds();

	BMenuBar* menuBar = new BMenuBar(BRect(0, 0, bounds.right, 18), "menu");

	fFileMenu = new BMenu(T(kStrFile));
	fFileMenu->AddItem(fNewItem
		= new BMenuItem(T(kStrNew), new BMessage(kMsgNew), 'N'));
	fFileMenu->AddItem(fOpenItem
		= new BMenuItem(T(kStrOpen), new BMessage(kMsgOpen), 'O'));
	fFileMenu->AddItem(fSaveItem
		= new BMenuItem(T(kStrSave), new BMessage(kMsgSave), 'S'));
	fFileMenu->AddItem(fSaveAsItem
		= new BMenuItem(T(kStrSaveAs), new BMessage(kMsgSaveAs)));
	fFileMenu->AddSeparatorItem();
	fFileMenu->AddItem(fExportItem
		= new BMenuItem(T(kStrExportHtml), new BMessage(kMsgExportHtml), 'E'));
	fFileMenu->AddItem(fEmbedItem
		= new BMenuItem(T(kStrEmbedImages), new BMessage(kMsgEmbedImages)));
	fEmbedItem->SetMarked(sEmbedImages);
	fFileMenu->AddItem(fPdfItem
		= new BMenuItem(T(kStrExportPdf), new BMessage(kMsgExportPdf), 'E',
			B_SHIFT_KEY));
	fFileMenu->AddSeparatorItem();
	fFileMenu->AddItem(fQuitItem
		= new BMenuItem(T(kStrQuit), new BMessage(B_QUIT_REQUESTED), 'Q'));
	menuBar->AddItem(fFileMenu);

	fViewMenu = new BMenu(T(kStrView));
	fViewMenu->AddItem(fBiggerItem
		= new BMenuItem(T(kStrBigger), new BMessage(kMsgBigger), '+'));
	fViewMenu->AddItem(fSmallerItem
		= new BMenuItem(T(kStrSmaller), new BMessage(kMsgSmaller), '-'));
	fViewMenu->AddSeparatorItem();
	fViewMenu->AddItem(fDarkItem
		= new BMenuItem(T(kStrDark), new BMessage(kMsgTheme), 'D'));
	fDarkItem->SetMarked(sDark);
	fViewMenu->AddSeparatorItem();
	fViewMenu->AddItem(fPreviewItem
		= new BMenuItem(T(kStrPreview), new BMessage(kMsgTogglePreview), 'P'));
	fViewMenu->AddItem(fBrowserItem
		= new BMenuItem(T(kStrPreviewBrowser), new BMessage(kMsgPreviewBrowser),
			'P', B_SHIFT_KEY));
	menuBar->AddItem(fViewMenu);

	fLanguageMenu = new BMenu(T(kStrLanguage));
	fLanguageMenu->SetRadioMode(true);
	BMessage* english = new BMessage(kMsgLanguage);
	english->AddBool("korean", false);
	BMessage* korean = new BMessage(kMsgLanguage);
	korean->AddBool("korean", true);
	fLanguageMenu->AddItem(fEnglishItem
		= new BMenuItem(T(kStrEnglish), english));
	fLanguageMenu->AddItem(fKoreanItem
		= new BMenuItem(T(kStrKorean), korean));
	(sStrings == kStringsKo ? fKoreanItem : fEnglishItem)->SetMarked(true);
	menuBar->AddItem(fLanguageMenu);

	AddChild(menuBar);

	BRect textFrame = bounds;
	textFrame.top = menuBar->Bounds().bottom + 1;
	textFrame.bottom -= 22;
	textFrame.right -= B_V_SCROLL_BAR_WIDTH;

	fText = new MarkdownView(textFrame);
	fText->SetChangeTarget(this);

	BScrollView* scroll = new BScrollView("scroll", fText,
		B_FOLLOW_ALL, 0, false, true, B_PLAIN_BORDER);
	AddChild(scroll);

	// The status line sits in its own strip rather than directly on the
	// window: a BStringView only paints behind its own text, so in the dark
	// theme the panel colour would show through everywhere around it.
	fFooter = new BView(BRect(0, bounds.bottom - 21, bounds.right,
		bounds.bottom), "footer", B_FOLLOW_LEFT_RIGHT | B_FOLLOW_BOTTOM,
		B_WILL_DRAW);
	AddChild(fFooter);

	fStatus = new BStringView(BRect(10, 3, bounds.right - 10, 19), "status",
		"", B_FOLLOW_LEFT_RIGHT | B_FOLLOW_TOP);
	fFooter->AddChild(fStatus);

	fText->MakeFocus(true);
	_ApplyTheme();
	_UpdateStatus();
}


void
EditorWindow::_SetFontSize(float size)
{
	if (size < kMinFontSize || size > kMaxFontSize)
		return;

	sBaseSize = size;
	build_styles();
	_ApplyTheme();
	fText->Restyle();
	save_settings();
	_UpdateStatus();
	_UpdatePreview();
}


// The page colour lives on the view, not in the run array, so it has to be
// pushed separately whenever the palette changes.
void
EditorWindow::_ApplyTheme()
{
	fText->SetViewColor(sPaper);
	fText->SetLowColor(sPaper);
	fText->Invalidate();

	// A shade off the page so the strip reads as a separate band in both
	// themes, rather than as the bottom of the document.
	rgb_color strip = sDark
		? tint_color(sPaper, B_LIGHTEN_1_TINT)
		: tint_color(sPaper, B_DARKEN_1_TINT);
	// The quote colour is deliberately faint against the page; on the strip
	// it was too faint to read, so the label follows the body text instead.
	rgb_color label = sStyles[kStyleBody].color;

	fFooter->SetViewColor(strip);
	fFooter->SetLowColor(strip);
	fFooter->Invalidate();

	fStatus->SetViewColor(strip);
	fStatus->SetLowColor(strip);
	fStatus->SetHighColor(label);
	fStatus->Invalidate();

	fDarkItem->SetMarked(sDark);
}


void
EditorWindow::_New()
{
	fText->SetDirectory("");
	fText->LoadText("");
	fPath = "";
	fDirty = false;
	_UpdateStatus();
	_UpdatePreview();
}


void
EditorWindow::_Load(const entry_ref& ref)
{
	BPath path(&ref);
	BFile file(path.Path(), B_READ_ONLY);
	if (file.InitCheck() != B_OK) {
		BString message(T(kStrCannotOpen));
		message << strerror(file.InitCheck());
		BAlert* alert = new BAlert("R Markdown", message.String(), "OK");
		alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
		alert->Go(NULL);
		return;
	}

	off_t size = 0;
	file.GetSize(&size);
	if (size < 0 || size > 8 * 1024 * 1024)
		size = 8 * 1024 * 1024;

	char* buffer = (char*)malloc(size + 1);
	if (buffer == NULL)
		return;

	ssize_t read = file.Read(buffer, size);
	if (read < 0)
		read = 0;
	buffer[read] = '\0';

	fPath = path.Path();
	// Before the text, so the first styling pass finds the images.
	fText->SetDirectory(directory_of(fPath).String());
	fText->LoadText(buffer);
	free(buffer);

	fDirty = false;
	_UpdateStatus();
	_UpdatePreview();
}


void
EditorWindow::_Save(const char* path)
{
	BFile file(path, B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (file.InitCheck() != B_OK) {
		BString message(T(kStrCannotSave));
		message << strerror(file.InitCheck());
		BAlert* alert = new BAlert("R Markdown", message.String(), "OK");
		alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
		alert->Go(NULL);
		return;
	}

	const char* text = fText->Text();
	file.Write(text, fText->TextLength());

	bool moved = fPath != path;
	fPath = path;
	fDirty = false;
	if (moved) {
		// Relative image links now start from the new folder.
		fText->SetDirectory(directory_of(fPath).String());
		fText->Restyle();
	}
	_UpdateStatus();
}


BString
EditorWindow::_DocumentName() const
{
	BString name(T(kStrUntitled));
	if (fPath.Length() > 0) {
		int32 slash = fPath.FindLast('/');
		name = slash >= 0 ? fPath.String() + slash + 1 : fPath.String();
	}
	return name;
}


void
EditorWindow::_UpdateStatus()
{
	const char* text = fText->Text();
	int32 length = fText->TextLength();

	int32 words = 0;
	bool inWord = false;
	for (int32 i = 0; i < length; i++) {
		bool space = text[i] == ' ' || text[i] == '\n' || text[i] == '\t';
		if (!space && !inWord)
			words++;
		inWord = !space;
	}

	BString name = _DocumentName();

	char status[512];
	snprintf(status, sizeof(status), T(kStrStatusFmt), name.String(),
		fDirty ? T(kStrModified) : "", words, length);
	fStatus->SetText(status);

	BString title("R Markdown - ");
	title << name;
	SetTitle(title.String());
}


void
EditorWindow::_ApplyLanguage(bool korean)
{
	sStrings = korean ? kStringsKo : kStringsEn;

	fFileMenu->Superitem()->SetLabel(T(kStrFile));
	fNewItem->SetLabel(T(kStrNew));
	fOpenItem->SetLabel(T(kStrOpen));
	fSaveItem->SetLabel(T(kStrSave));
	fSaveAsItem->SetLabel(T(kStrSaveAs));
	fExportItem->SetLabel(T(kStrExportHtml));
	fEmbedItem->SetLabel(T(kStrEmbedImages));
	fPdfItem->SetLabel(T(kStrExportPdf));
	fQuitItem->SetLabel(T(kStrQuit));

	fViewMenu->Superitem()->SetLabel(T(kStrView));
	fBiggerItem->SetLabel(T(kStrBigger));
	fSmallerItem->SetLabel(T(kStrSmaller));
	fDarkItem->SetLabel(T(kStrDark));
	fPreviewItem->SetLabel(T(kStrPreview));
	fBrowserItem->SetLabel(T(kStrPreviewBrowser));

	fLanguageMenu->Superitem()->SetLabel(T(kStrLanguage));
	fEnglishItem->SetLabel(T(kStrEnglish));
	fKoreanItem->SetLabel(T(kStrKorean));
	(korean ? fKoreanItem : fEnglishItem)->SetMarked(true);

	_UpdateStatus();
	_UpdatePreview();
	fText->Invalidate();
}


status_t
EditorWindow::_WriteHtml(const char* path, bool forBrowser)
{
	BString target(path);

	export_context context;
	context.documentDirectory = directory_of(fPath);
	context.exportDirectory = directory_of(target);
	context.embed = sEmbedImages && !forBrowser;
	context.absolute = forBrowser;

	const char* text = fText->Text();
	int32 length = fText->TextLength();
	BString name = _DocumentName();

	md_html_options options;
	md_html_options_init(options);
	options.standalone = true;
	options.fallbackTitle = name.String();
	options.language = md_guess_language(text, length);
	options.imageHook = export_image_hook;
	options.imageCookie = &context;

	MdBuffer html;
	md_render_html(text, length, options, html);

	BFile file(path, B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	status_t status = file.InitCheck();
	if (status != B_OK)
		return status;

	ssize_t written = file.Write(html.String(), html.Length());
	if (written < 0)
		return (status_t)written;
	if ((size_t)written != html.Length())
		return B_IO_ERROR;

	BNodeInfo info(&file);
	info.SetType("text/html");
	return B_OK;
}


void
EditorWindow::_ExportHtml(const char* path)
{
	status_t status = _WriteHtml(path, false);
	if (status == B_OK)
		return;

	BString message(T(kStrCannotExport));
	message << strerror(status);
	BAlert* alert = new BAlert("R Markdown", message.String(), "OK");
	alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
	alert->Go(NULL);
}


void
EditorWindow::_ShowExportPanel(BFilePanel*& panel, uint32 what,
	const char* title, const char* extension)
{
	if (panel == NULL) {
		panel = new BFilePanel(B_SAVE_PANEL, new BMessenger(this), NULL, 0,
			false, new BMessage(what));
	}
	BString name = fPath.Length() > 0 ? _DocumentName()
		: BString(T(kStrUntitled));
	int32 dot = name.FindLast('.');
	if (dot > 0)
		name.Truncate(dot);
	name << extension;

	panel->Window()->SetTitle(title);
	if (fPath.Length() > 0)
		panel->SetPanelDirectory(directory_of(fPath).String());
	panel->SetSaveText(name.String());
	panel->Show();
}


// A4 pages with the fonts embedded; see PdfExport.cpp.
void
EditorWindow::_ExportPdf(const char* path)
{
	BString name = _DocumentName();
	BString directory = directory_of(fPath);
	const char* text = fText->Text();
	int32 length = fText->TextLength();

	pdf_export_options options;
	options.title = name.String();
	options.directory = directory.String();
	options.language = md_guess_language(text, length);
	options.imageWord = T(kStrImage);
	options.missingWord = T(kStrImageMissing);

	status_t status = pdf_export(text, length, path, options);
	if (status == B_OK)
		return;

	BString message(T(kStrCannotExport));
	message << strerror(status);
	BAlert* alert = new BAlert("R Markdown", message.String(), "OK");
	alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
	alert->Go(NULL);
}


// Writes the page to the temp folder, with images as file:// links, and
// opens it in whatever handles text/html -- WebPositive on a stock system.
void
EditorWindow::_PreviewInBrowser()
{
	BPath path;
	if (find_directory(B_SYSTEM_TEMP_DIRECTORY, &path) != B_OK)
		path.SetTo("/tmp");
	path.Append("rmarkdown-preview.html");

	status_t status = _WriteHtml(path.Path(), true);
	entry_ref ref;
	if (status == B_OK)
		status = get_ref_for_path(path.Path(), &ref);
	if (status == B_OK)
		status = be_roster->Launch(&ref);
	if (status == B_OK || status == B_ALREADY_RUNNING)
		return;

	BString message(T(kStrCannotExport));
	message << strerror(status);
	BAlert* alert = new BAlert("R Markdown", message.String(), "OK");
	alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
	alert->Go(NULL);
}


// The part of the screen windows should use: the screen less the Deskbar.
// A Deskbar along the top or bottom takes its height off; one in a corner
// (or along a side) takes its width off that side, so nothing is placed
// under it.
static BRect
usable_screen_frame(BWindow* window)
{
	BRect screen = BScreen(window).Frame();
	BDeskbar deskbar;
	BRect bar = deskbar.Frame();
	if (!bar.IsValid() || !bar.Intersects(screen))
		return screen;
	switch (deskbar.Location()) {
		case B_DESKBAR_TOP:
			screen.top = bar.bottom + 1;
			break;
		case B_DESKBAR_BOTTOM:
			screen.bottom = bar.top - 1;
			break;
		case B_DESKBAR_LEFT_TOP:
		case B_DESKBAR_LEFT_BOTTOM:
			screen.left = bar.right + 1;
			break;
		case B_DESKBAR_RIGHT_TOP:
		case B_DESKBAR_RIGHT_BOTTOM:
		default:
			screen.right = bar.left - 1;
			break;
	}
	return screen;
}


// Where the preview opens: beside the editor (right, else left) when the
// usable part of the screen has room for a reasonable width there, else over
// the editor's right side; never under the Deskbar or off the screen.
BRect
EditorWindow::_PreviewFrame()
{
	BRect frame = Frame();
	BRect decorated = DecoratorFrame();
	BRect usable = usable_screen_frame(this);
	// The window border and tab around the content frame, the same for the
	// preview as for this window.
	float borderLeft = frame.left - decorated.left;
	float borderTop = frame.top - decorated.top;
	float borderRight = decorated.right - frame.right;
	float borderBottom = decorated.bottom - frame.bottom;
	const float gap = 8;
	const float minWidth = 320;
	float wanted = floorf(frame.Width() * 0.8f);

	BRect preview(frame);
	float roomRight = usable.right - borderRight - (decorated.right + gap + borderLeft);
	float roomLeft = (decorated.left - gap - borderRight) - (usable.left + borderLeft);
	if (roomRight >= minWidth || (roomRight >= roomLeft && roomRight >= wanted)) {
		preview.left = decorated.right + gap + borderLeft;
		preview.right = preview.left + (roomRight < wanted ? roomRight : wanted);
	} else if (roomLeft >= minWidth) {
		preview.right = decorated.left - gap - borderRight;
		preview.left = preview.right - (roomLeft < wanted ? roomLeft : wanted);
	} else {
		// No room beside it: over its right side, a little lower so both
		// tabs show.
		float width = wanted;
		float most = usable.Width() - borderLeft - borderRight;
		if (width > most)
			width = most;
		preview.right = usable.right - borderRight;
		if (preview.right > frame.right)
			preview.right = frame.right;
		preview.left = preview.right - width;
		if (preview.left < usable.left + borderLeft) {
			preview.left = usable.left + borderLeft;
			preview.right = preview.left + width;
		}
		preview.OffsetBy(0, 30);
	}
	// Inside the usable frame vertically too.
	if (preview.bottom > usable.bottom - borderBottom)
		preview.bottom = usable.bottom - borderBottom;
	if (preview.top < usable.top + borderTop)
		preview.top = usable.top + borderTop;
	if (preview.Height() < 100)
		preview.bottom = preview.top + 100;
	return preview;
}


float
EditorWindow::_ScrollFraction()
{
	BScrollBar* bar = fText->ScrollBar(B_VERTICAL);
	if (bar == NULL)
		return 0;
	float min, max;
	bar->GetRange(&min, &max);
	return max > 0 ? bar->Value() / max : 0;
}


void
EditorWindow::_TogglePreview()
{
	if (fPreview == NULL) {
		fPreview = new PreviewWindow(_PreviewFrame(), BMessenger(this));
	}

	if (fPreviewShown) {
		fPreview->Lock();
		fPreview->Hide();
		fPreview->Unlock();
		fPreviewShown = false;
	} else {
		fPreviewShown = true;
		_UpdatePreview();
		fPreview->Lock();
		if (fPreview->IsHidden())
			fPreview->Show();
		fPreview->Unlock();
	}
	fPreviewItem->SetMarked(fPreviewShown);
}


// Sends the whole text along; the preview lays it out on its own thread, so
// the editor only pays for the copy.
void
EditorWindow::_UpdatePreview()
{
	if (fPreview == NULL || !fPreviewShown)
		return;

	BString title(T(kStrPreview));
	title << " - " << _DocumentName();

	BMessage update(kMsgPreviewUpdate);
	update.AddString("text", fText->Text());
	update.AddString("directory", directory_of(fPath));
	update.AddString("title", title);
	update.AddBool("dark", sDark);
	update.AddFloat("size", sBaseSize);
	update.AddFloat("fraction", _ScrollFraction());
	BMessenger(fPreview).SendMessage(&update);
}


void
EditorWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgRestyle:
		{
			fDirty = true;
			// One-shot: the runner is replaced on every keystroke, so a burst
			// of typing collapses into a single pass once it stops.
			delete fRestyleRunner;
			fRestyleRunner = new BMessageRunner(BMessenger(this),
				new BMessage('rsdo'), kRestyleDelay, 1);
			break;
		}

		case 'rsdo':
			delete fRestyleRunner;
			fRestyleRunner = NULL;
			fText->Restyle();
			_UpdateStatus();
			_UpdatePreview();
			break;

		case kMsgNew:
			_New();
			break;

		case kMsgOpen:
			if (fOpenPanel == NULL) {
				fOpenPanel = new BFilePanel(B_OPEN_PANEL,
					new BMessenger(this), NULL, 0, false);
			}
			fOpenPanel->Window()->SetTitle(T(kStrOpenPanel));
			fOpenPanel->Show();
			break;

		case B_REFS_RECEIVED:
		{
			entry_ref ref;
			if (message->FindRef("refs", &ref) == B_OK)
				_Load(ref);
			break;
		}

		case kMsgSave:
			if (fPath.Length() > 0) {
				_Save(fPath.String());
				break;
			}
			// With no path yet this is Save as.
			// fall through

		case kMsgSaveAs:
			if (fSavePanel == NULL) {
				fSavePanel = new BFilePanel(B_SAVE_PANEL,
					new BMessenger(this), NULL, 0, false);
			}
			fSavePanel->Window()->SetTitle(T(kStrSavePanel));
			fSavePanel->SetSaveText("Untitled.md");
			fSavePanel->Show();
			break;

		case B_SAVE_REQUESTED:
		{
			entry_ref directory;
			const char* name = NULL;
			if (message->FindRef("directory", &directory) == B_OK
				&& message->FindString("name", &name) == B_OK) {
				BPath path(&directory);
				path.Append(name);
				_Save(path.Path());
			}
			break;
		}

		case kMsgExportHtml:
			_ShowExportPanel(fExportPanel, kMsgExportHtmlTo,
				T(kStrExportPanel), ".html");
			break;

		case kMsgExportPdf:
			_ShowExportPanel(fPdfPanel, kMsgExportPdfTo,
				T(kStrExportPdfPanel), ".pdf");
			break;

		case kMsgExportHtmlTo:
		case kMsgExportPdfTo:
		{
			// From the save panel, or with a "path" from a script.
			const char* target = NULL;
			entry_ref directory;
			const char* name = NULL;
			BPath path;
			if (message->FindString("path", &target) == B_OK)
				path.SetTo(target);
			else if (message->FindRef("directory", &directory) == B_OK
				&& message->FindString("name", &name) == B_OK) {
				path.SetTo(&directory);
				path.Append(name);
			} else
				break;
			if (message->what == kMsgExportPdfTo)
				_ExportPdf(path.Path());
			else
				_ExportHtml(path.Path());
			break;
		}

		case kMsgEmbedImages:
			sEmbedImages = !sEmbedImages;
			fEmbedItem->SetMarked(sEmbedImages);
			save_settings();
			break;

		case kMsgTogglePreview:
			_TogglePreview();
			break;

		case kMsgPreviewClosed:
			fPreviewShown = false;
			fPreviewItem->SetMarked(false);
			break;

		case kMsgPreviewBrowser:
			_PreviewInBrowser();
			break;

		case kMsgEditorScrolled:
			if (fPreview != NULL && fPreviewShown) {
				BMessage scroll(kMsgPreviewScroll);
				scroll.AddFloat("fraction", _ScrollFraction());
				BMessenger(fPreview).SendMessage(&scroll);
			}
			break;

		case kMsgBigger:
			_SetFontSize(sBaseSize + 1);
			break;

		case kMsgSmaller:
			_SetFontSize(sBaseSize - 1);
			break;

		case kMsgTheme:
			sDark = !sDark;
			build_styles();
			_ApplyTheme();
			fText->Restyle();
			save_settings();
			_UpdatePreview();
			break;

		case kMsgLanguage:
		{
			bool korean = false;
			message->FindBool("korean", &korean);
			_ApplyLanguage(korean);
			break;
		}

		default:
			BWindow::MessageReceived(message);
			break;
	}
}


bool
EditorWindow::QuitRequested()
{
	delete fRestyleRunner;
	fRestyleRunner = NULL;

	sQuitting = true;
	if (fPreview != NULL && fPreview->Lock()) {
		fPreview->Quit();
		fPreview = NULL;
	}

	be_app->PostMessage(B_QUIT_REQUESTED);
	return true;
}


// #pragma mark -


static void
choose_language()
{
	BMessage preferred;
	if (BLocaleRoster::Default()->GetPreferredLanguages(&preferred) != B_OK)
		return;

	const char* language = NULL;
	for (int32 i = 0;
			preferred.FindString("language", i, &language) == B_OK; i++) {
		if (language != NULL && strncmp(language, "ko", 2) == 0) {
			sStrings = kStringsKo;
			return;
		}
	}
}


// Files arrive two ways: as arguments when started from a shell, and as refs
// when opened from Tracker or handed to a copy that is already running. Both
// end up at the same window, so the second one does not open a second editor.
class MarkdownApp : public BApplication {
public:
	MarkdownApp()
		:
		BApplication(kAppSignature),
		fWindow(NULL),
		fHavePending(false)
	{
	}

	virtual void ReadyToRun()
	{
		if (fWindow == NULL) {
			fWindow = new EditorWindow();
			fWindow->Show();
		}

		if (fHavePending) {
			fHavePending = false;
			_OpenLocked(fPending);
		}
	}

	virtual void ArgvReceived(int32 argc, char** argv)
	{
		if (argc < 2)
			return;

		entry_ref ref;
		if (get_ref_for_path(argv[1], &ref) != B_OK)
			return;

		if (fWindow != NULL)
			_OpenLocked(ref);
		else {
			fPending = ref;
			fHavePending = true;
		}
	}

	virtual void RefsReceived(BMessage* message)
	{
		entry_ref ref;
		if (message->FindRef("refs", &ref) != B_OK)
			return;

		if (fWindow != NULL) {
			_OpenLocked(ref);
			fWindow->Activate(true);
		} else {
			fPending = ref;
			fHavePending = true;
		}
	}

	virtual bool QuitRequested()
	{
		sQuitting = true;
		return BApplication::QuitRequested();
	}

private:
	// Every one of these runs on the application thread, which may not touch
	// another looper's views: doing so tripped "Looper must be locked" on the
	// first file opened from the command line.
	void _OpenLocked(const entry_ref& ref)
	{
		if (fWindow == NULL || !fWindow->Lock())
			return;
		fWindow->Open(ref);
		fWindow->Unlock();
	}

			EditorWindow*	fWindow;
			entry_ref		fPending;
			bool			fHavePending;
};


int
main(void)
{
	MarkdownApp app;

	choose_language();
	sBaseSize = be_plain_font->Size();

	// Start in whichever theme the desktop is using: if the system's document
	// background is dark, a white page would be the odd one out.
	rgb_color background = ui_color(B_DOCUMENT_BACKGROUND_COLOR);
	sDark = (background.red + background.green + background.blue) < 3 * 128;

	// A saved choice wins over the desktop's, since it was made deliberately.
	load_settings();

	build_styles();

	ImageLoader* loader = new ImageLoader();
	loader->Run();
	sImageLoader = BMessenger(loader);

	app.Run();

	if (loader->Lock())
		loader->Quit();
	return 0;
}
