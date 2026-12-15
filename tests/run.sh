#!/bin/sh
# Builds and runs the host tests of the converter and the PDF writer with the
# host's C++ compiler, in strict C++98 like the gcc 2.95 the 32-bit Haiku
# build uses.
#
#   tests/run.sh            CXX defaults to c++
set -e

HERE="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${TMPDIR:-/tmp}/rmarkdown-tests.$$"
trap 'rm -f "$OUT" "$OUT.pdf"' EXIT

${CXX:-c++} -std=c++98 -pedantic -Wall -Wextra -Wno-long-long -O1 \
	-o "$OUT" "$HERE/tests/run_tests.cpp" "$HERE/MarkdownHtml.cpp"
"$OUT" "$HERE/tests/fixtures"

${CXX:-c++} -std=c++98 -pedantic -Wall -Wextra -Wno-long-long -O1 \
	-o "$OUT.pdf" "$HERE/tests/pdf_tests.cpp" "$HERE/PdfWriter.cpp" \
	"$HERE/FontFile.cpp" "$HERE/MarkdownHtml.cpp"
"$OUT.pdf"
