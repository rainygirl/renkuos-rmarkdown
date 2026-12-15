#!/bin/sh
# Builds and runs the host tests of the converter, the PDF writer and the
# font subsetters with the host's C++ compiler, in strict C++98 like the
# gcc 2.95 the 32-bit Haiku build uses.
#
#   tests/run.sh            CXX defaults to c++
#
# The CFF tests also cut every glyph of the CFF and CFF2 fonts they find
# on the host (Noto Sans CJK VF on Haiku), and of any listed in
# RMD_TEST_FONTS (paths separated by colons).
set -e

HERE="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${TMPDIR:-/tmp}/rmarkdown-tests.$$"
trap 'rm -f "$OUT" "$OUT.pdf" "$OUT.cff"' EXIT

${CXX:-c++} -std=c++98 -pedantic -Wall -Wextra -Wno-long-long -O1 \
	-o "$OUT" "$HERE/tests/run_tests.cpp" "$HERE/MarkdownHtml.cpp"
"$OUT" "$HERE/tests/fixtures"

${CXX:-c++} -std=c++98 -pedantic -Wall -Wextra -Wno-long-long -O1 \
	-o "$OUT.pdf" "$HERE/tests/pdf_tests.cpp" "$HERE/PdfWriter.cpp" \
	"$HERE/FontFile.cpp" "$HERE/FontFileCff.cpp" "$HERE/MarkdownHtml.cpp"
"$OUT.pdf"

${CXX:-c++} -std=c++98 -pedantic -Wall -Wextra -Wno-long-long -O1 \
	-o "$OUT.cff" "$HERE/tests/cff_tests.cpp" "$HERE/PdfWriter.cpp" \
	"$HERE/FontFile.cpp" "$HERE/FontFileCff.cpp" "$HERE/MarkdownHtml.cpp"
"$OUT.cff"
