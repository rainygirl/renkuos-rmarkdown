/*
 * Host tests for MarkdownHtml: every tests/fixtures/NAME.md is rendered as a
 * body fragment and compared with NAME.html byte for byte, then the helpers
 * the app uses for image export are checked one by one.
 *
 *   tests/run.sh
 *
 * Plain C++98 like the code it tests, so it builds with any host compiler.
 */

#include "../MarkdownHtml.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


static int sFailures = 0;
static int sChecks = 0;


static char*
read_file(const char* path, size_t* length)
{
	FILE* file = fopen(path, "rb");
	if (file == NULL)
		return NULL;

	MdBuffer buffer;
	char chunk[4096];
	size_t got;
	while ((got = fread(chunk, 1, sizeof(chunk), file)) > 0)
		buffer.Append(chunk, got);
	fclose(file);

	*length = buffer.Length();
	return buffer.Detach();
}


static void
check_text(const char* name, const char* got, size_t gotLength,
	const char* expected, size_t expectedLength)
{
	sChecks++;
	if (gotLength == expectedLength && memcmp(got, expected, gotLength) == 0)
		return;

	sFailures++;
	size_t at = 0;
	while (at < gotLength && at < expectedLength && got[at] == expected[at])
		at++;
	fprintf(stderr, "FAIL %s: differs at byte %lu\n--- expected\n%.*s"
		"--- got\n%.*s---\n", name, (unsigned long)at, (int)expectedLength,
		expected, (int)gotLength, got);
}


static void
check(const char* name, const char* got, const char* expected)
{
	check_text(name, got, strlen(got), expected, strlen(expected));
}


static void
check_true(const char* name, bool value)
{
	sChecks++;
	if (!value) {
		sFailures++;
		fprintf(stderr, "FAIL %s\n", name);
	}
}


static void
run_fixtures(const char* directory)
{
	DIR* dir = opendir(directory);
	if (dir == NULL) {
		fprintf(stderr, "cannot open %s\n", directory);
		sFailures++;
		return;
	}

	struct dirent* entry;
	while ((entry = readdir(dir)) != NULL) {
		size_t nameLength = strlen(entry->d_name);
		if (nameLength < 4
			|| strcmp(entry->d_name + nameLength - 3, ".md") != 0) {
			continue;
		}

		MdBuffer source;
		source.Append(directory);
		source.Append('/');
		source.Append(entry->d_name);

		MdBuffer expectedPath;
		expectedPath.Append(source.String(), source.Length() - 3);
		expectedPath.Append(".html");

		size_t markdownLength = 0;
		size_t expectedLength = 0;
		char* markdown = read_file(source.String(), &markdownLength);
		char* expected = read_file(expectedPath.String(), &expectedLength);
		if (markdown == NULL || expected == NULL) {
			fprintf(stderr, "FAIL %s: missing %s\n", entry->d_name,
				markdown == NULL ? "markdown" : "expected html");
			sFailures++;
			sChecks++;
		} else {
			md_html_options options;
			md_html_options_init(options);
			MdBuffer html;
			md_render_html(markdown, markdownLength, options, html);
			check_text(entry->d_name, html.String(), html.Length(), expected,
				expectedLength);
		}
		free(markdown);
		free(expected);
	}
	closedir(dir);
}


// Embeds every local image as "data:<type>;base64,...", which is what the
// app's hook does after reading the file.
static bool
embed_hook(const char* source, size_t length, MdBuffer& url, void* cookie)
{
	MdBuffer path;
	if (!md_url_to_path(source, length, path))
		return false;

	const char* content = (const char*)cookie;
	const char* type = md_image_mime_type(content, strlen(content),
		path.String());
	if (type == NULL)
		return false;
	url.Append("data:");
	url.Append(type);
	url.Append(";base64,");
	md_base64(content, strlen(content), url);
	return true;
}


static void
run_unit_tests()
{
	// base64, padding included
	{
		const char* cases[][2] = {
			{ "", "" }, { "f", "Zg==" }, { "fo", "Zm8=" }, { "foo", "Zm9v" },
			{ "foob", "Zm9vYg==" }, { "fooba", "Zm9vYmE=" },
			{ "foobar", "Zm9vYmFy" }, { "\xed\x95\x9c", "7ZWc" }
		};
		for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
			MdBuffer out;
			md_base64(cases[i][0], strlen(cases[i][0]), out);
			check("base64", out.String(), cases[i][1]);
		}
	}

	// image type sniffing beats the name
	check("mime png", md_image_mime_type("\x89PNG\r\n\x1a\n....", 12,
		"x.jpg"), "image/png");
	check("mime jpeg", md_image_mime_type("\xff\xd8\xff\xe0", 4, NULL),
		"image/jpeg");
	check("mime gif", md_image_mime_type("GIF89a..", 8, NULL), "image/gif");
	check("mime webp", md_image_mime_type("RIFF\0\0\0\0WEBPVP8 ", 16, NULL),
		"image/webp");
	check("mime svg by name", md_image_mime_type("<svg>", 5, "a/B.SVG"),
		"image/svg+xml");
	check_true("mime unknown", md_image_mime_type("hello", 5, "a.txt")
		== NULL);

	// remote or local
	check_true("remote http", md_url_is_remote("http://a/b.png", 14));
	check_true("remote protocol-relative", md_url_is_remote("//a/b.png", 9));
	check_true("remote data", md_url_is_remote("data:image/png;base64,", 22));
	check_true("local relative", !md_url_is_remote("img/a.png", 9));
	check_true("local file", !md_url_is_remote("file:///a.png", 13));
	check_true("local absolute", !md_url_is_remote("/boot/a.png", 11));

	// sources to paths
	{
		MdBuffer path;
		check_true("to path file", md_url_to_path("file:///boot/home/a%20b.png",
			27, path));
		check("to path file value", path.String(), "/boot/home/a b.png");
	}
	{
		MdBuffer path;
		const char* source = "img/%ED%95%9C.png?v=2#top";
		md_url_to_path(source, strlen(source), path);
		check("to path decoded", path.String(), "img/\xed\x95\x9c.png");
	}
	{
		MdBuffer path;
		check_true("to path remote", !md_url_to_path("https://x/y.png", 15,
			path));
	}

	// joining and relative paths
	{
		MdBuffer out;
		md_join_path("/boot/home/docs", "../pics/./a.png", out);
		check("join", out.String(), "/boot/home/pics/a.png");
	}
	{
		MdBuffer out;
		md_join_path("/boot/home/docs", "/tmp//x.png", out);
		check("join absolute", out.String(), "/tmp/x.png");
	}
	{
		MdBuffer out;
		md_join_path("/", "../../a", out);
		check("join above root", out.String(), "/a");
	}
	{
		MdBuffer out;
		md_relative_path("/boot/home/docs", "/boot/home/docs/img/a.png", out);
		check("relative below", out.String(), "img/a.png");
	}
	{
		MdBuffer out;
		md_relative_path("/boot/home/export", "/boot/home/docs/a.png", out);
		check("relative sideways", out.String(), "../docs/a.png");
	}
	{
		MdBuffer out;
		md_relative_path("/boot/home/a/b/c", "/boot/x.png", out);
		check("relative up", out.String(), "../../../../x.png");
	}

	// a whole page: title from the first heading, styles, UTF-8
	{
		const char* markdown = "Intro\n\n# 회의록 *2026*\n\n## Second\n";
		md_html_options options;
		md_html_options_init(options);
		options.standalone = true;
		options.fallbackTitle = "notes.md";
		options.language = "ko";
		MdBuffer html;
		md_render_html(markdown, strlen(markdown), options, html);
		const char* page = html.String();
		check_true("page doctype", strncmp(page, "<!DOCTYPE html>\n<html "
			"lang=\"ko\">\n<head>\n<meta charset=\"utf-8\" />", 60) == 0);
		check_true("page title", strstr(page,
			"<title>회의록 2026</title>") != NULL);
		check_true("page style", strstr(page, "<style>\n") != NULL
			&& strstr(page, "border-collapse") != NULL);
		check_true("page body", strstr(page, "<main>\n<p>Intro</p>\n"
			"<h1>회의록 <em>2026</em></h1>\n<h2>Second</h2>\n</main>\n"
			"</body>\n</html>\n") != NULL);
	}
	{
		const char* markdown = "no heading here";
		md_html_options options;
		md_html_options_init(options);
		options.standalone = true;
		options.fallbackTitle = "a<b>.md";
		MdBuffer html;
		md_render_html(markdown, strlen(markdown), options, html);
		check_true("page fallback title", strstr(html.String(),
			"<title>a&lt;b&gt;.md</title>") != NULL);
		check_true("page without lang", strstr(html.String(),
			"<html>\n") != NULL);
	}

	// the image hook: local images embedded, remote ones left alone
	{
		const char* markdown = "![logo](img/logo.png) ![web](https://e.x/a.png)";
		md_html_options options;
		md_html_options_init(options);
		options.imageHook = embed_hook;
		options.imageCookie = (void*)"\x89PNG\r\n\x1a\n";
		MdBuffer html;
		md_render_html(markdown, strlen(markdown), options, html);
		check("image hook", html.String(),
			"<p><img src=\"data:image/png;base64,iVBORw0KGgo=\" alt=\"logo\" />"
			" <img src=\"https://e.x/a.png\" alt=\"web\" /></p>\n");
	}

	// the page language from the script
	{
		const char* korean = "# 제목\n\n日本語 한국어 문장";
		const char* japanese = "これは日本語の文章です。";
		const char* chinese = "中文文本";
		check("lang ko", md_guess_language(korean, strlen(korean)), "ko");
		check("lang ja", md_guess_language(japanese, strlen(japanese)), "ja");
		check("lang zh", md_guess_language(chinese, strlen(chinese)), "zh");
		check_true("lang none", md_guess_language("plain", 5) == NULL);
	}

	// table detection as the editor asks for it
	check_true("table start", md_is_table_start("| a | b |", 9, "|---|:-:|",
		9));
	check_true("table count mismatch", !md_is_table_start("| a | b |", 9,
		"|---|", 5));
	check_true("table needs pipes", !md_is_table_start("a", 1, "---", 3));

	// a document that ends without a newline, and one that is empty
	{
		MdBuffer html;
		md_html_options options;
		md_html_options_init(options);
		md_render_html("", 0, options, html);
		check("empty", html.String(), "");
	}
}


int
main(int argc, char** argv)
{
	const char* directory = argc > 1 ? argv[1] : "tests/fixtures";
	run_fixtures(directory);
	run_unit_tests();

	printf("%d checks, %d failed\n", sChecks, sFailures);
	return sFailures == 0 ? 0 : 1;
}
