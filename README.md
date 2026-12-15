<img src="icon.png" width="64" align="left" alt="">

# R Markdown for Haiku OS

[한국어](README.ko.md)

A Markdown editor that styles the text in place. The document stays plain Markdown — the syntax characters are never hidden or rewritten, just dimmed, while what they mark up is styled. A heading looks like a heading and **bold** looks bold, but the file on disk is exactly what you typed and the caret can reach every character.

![The editor, dark mode](screenshots/window.png)

## Requirements

Haiku OS (x86 or x86_64). Build it on the machine you are going to run it on — no cross-compiler needed.

Also builds and runs on arm64, cross-compiled against the Haiku kits; it needs nothing outside them.

## Install

### From the package repository

32-bit x86 and arm64 packages are published at [pkgman.rainygirl.com](https://pkgman.rainygirl.com). Add the repository for your architecture and install:

```sh
pkgman add-repo https://pkgman.rainygirl.com/x86_gcc2   # 32-bit x86
pkgman add-repo https://pkgman.rainygirl.com/arm64      # arm64
pkgman install rmarkdown
```

### From source

```sh
./install.sh
```

This compiles it, puts the binary in `~/config/non-packaged/apps/`, adds it to **Deskbar → Applications**, and puts a link on the Desktop.

```sh
./install.sh --build-only   # compile in place, install nothing
./install.sh --uninstall    # remove it again
```

Or with one command, which picks the repository for the architecture by itself ([how it works](https://github.com/rainygirl/renkuos-rappmarket#install-with-one-command)):

```sh
curl -fsSL https://raw.githubusercontent.com/rainygirl/renkuos-rappmarket/main/install.sh | sh -s -- rmarkdown
```

## Using it

Open a file from **File → Open**, or pass it on the command line:

```sh
"R Markdown" notes.md
```

Styled: headings (`#` and underlined), bold, italic, bold italic, inline code, fenced code blocks, block quotes, bulleted, numbered and task lists, links, images, horizontal rules and GitHub tables.

- **Tables** are set in the fixed-width font with the pipes and the `|---|` row dimmed, so a table typed with its columns lined up stays lined up.
- **Image links** get a thumbnail in a strip on the right, beside the line, with the image's size under it (or "not found"). The text itself is never touched. Images are decoded by the Translation Kit on a thread of their own, so a large photo does not hold up typing. Relative paths are taken from the document's folder; web images are not fetched.

| Menu | |
|---|---|
| **File → Export as HTML…** | `Alt+E`. One self-contained `.html` page in UTF-8 with its style sheet inside (light and dark). Relative image paths still work wherever the page is saved |
| **File → Embed images in HTML** | Puts local images into the page as `data:` URIs, so the single file is all there is to send. Remembered between runs |
| **File → Export as PDF…** | `Shift+Alt+E`. A4 pages with the fonts and images inside; see [PDF](#pdf) |
| **View → Larger / Smaller text** | `Alt+plus` / `Alt+minus`, remembered between runs |
| **View → Dark mode** | `Alt+D`. First run follows the desktop theme, then remembers your choice |
| **View → Preview** | `Alt+P`. A read-only window with the document laid out: lists, quotes, aligned tables, images and rules. It follows the editor shortly after you stop typing, and scrolls with it |
| **View → Preview in browser** | `Shift+Alt+P`. Writes the page to the temporary folder and opens it in the web browser |
| **Language** | English or Korean; starts in the system language |

Korean and other input-method text entry works normally.

### What the export understands

CommonMark plus GitHub's tables and task lists: headings, emphasis, code spans and blocks (fenced or indented), nested and loose lists, block quotes, links, autolinks, images, rules, hard line breaks and the common `&entities;`. Emphasis next to Korean, Japanese or Chinese text works even where CommonMark would leave the asterisks, as in `**강조.**뒤`. Raw HTML in a document is shown as text, not passed into the page, and `javascript:` links are dropped. Reference-style links (`[text][ref]`) and footnotes are not supported.

### PDF

**File → Export as PDF…** sets the document on A4 pages (20 mm margins, page numbers at the foot) and saves a PDF that needs nothing else to be read: headings, paragraphs, nested and numbered lists, task lists, quotes, code blocks, tables (with the header row repeated on each page they run onto), rules, local images and clickable links. The page is always light, whichever theme the editor is in.

- **Real text.** The text is set in your plain and fixed fonts; characters they lack, such as Hangul or kana, come from a font on the system that has them (Noto Sans CJK on a stock system). Fonts are embedded as themselves, cut down to the glyphs the document uses, so the PDF stays small and the text is drawn by the reader's own font engine: TrueType and CFF (OpenType `.otf`) fonts as they are, and a variable CFF2 font like the stock Noto Sans CJK at the weight on screen (Regular, Bold), turned into TrueType outlines because its strokes overlap, which some readers cannot draw in a CFF font. What cannot be embedded that way (a variable TrueType font, a bold or italic app_server makes up, a font file the export cannot read) goes in as outlines instead. Either way the text can be selected, searched and copied out, Korean and Japanese included.
- **Bookmarks.** Every heading becomes a bookmark, nested by level, and the reader opens with them shown.
- **Links.** Web links open in the browser. A link to `#anchor` goes to the heading with that anchor, as GitHub makes them: `[Install](#install)`, `[설치](#설치)`.

Haiku has no PDF library, and RenkuOS ships no "PDF Writer" printer driver to print into (its printer add-ons are PostScript, PCL, LIPS, Gutenprint and Preview), so R Markdown lays the pages out itself and writes the file with a small PDF writer of its own (`PdfWriter.cpp`, and `FontFile.cpp` and `FontFileCff.cpp` for the fonts; no libraries).

## Building

```sh
tests/run.sh                  # the converter's tests, on any host with a C++ compiler
tools/cross-build.sh x86      # cross builds in local RenkuOS build containers
tools/make-hpkg.sh x86        # and the package from them
```

The converter (`MarkdownHtml.cpp`), the PDF writer (`PdfWriter.cpp`) and the font reader (`FontFile.cpp`, `FontFileCff.cpp`) are plain C++98 without the Haiku kits, which is what lets them be tested anywhere; `tools/cross-build.sh gcc2` checks that everything still builds with the gcc 2.95 of a 32-bit Haiku.

## License

MIT

## AI disclosure

Parts of R Markdown were developed with the assistance of AI coding tools
(Anthropic's Claude). All code has been reviewed and tested by the author.
