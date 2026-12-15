#!/bin/sh
# Makes the package from what tools/cross-build.sh left in dist/<arch>/:
#
#   tools/make-hpkg.sh arm64|x86_64|x86 [version]
#
#   arm64, x86_64   rmarkdown-<version>-<arch>.hpkg
#   x86             rmarkdown_x86-<version>-x86_gcc2.hpkg: the gcc2 hybrid's
#                   secondary-architecture (x86) build, which replaces an
#                   older primary-architecture "rmarkdown" package
#
# The version defaults to package/VERSION. The package is put together here
# and handed to the Linux build of RenkuOS's `package` tool in a container
# (it makes packages for every architecture). Writes dist/<name>.hpkg.
#
#   CONTAINER      default haiku-builder
#   PACKAGE_TOOL   default: the arm64 build tree's
set -e

ARCH="$1"
HERE="$(cd "$(dirname "$0")/.." && pwd)"
VERSION="${2:-$(cat "$HERE/package/VERSION")}"
CONTAINER="${CONTAINER:-haiku-builder}"
PACKAGE_TOOL="${PACKAGE_TOOL:-/root/renku-arm64-work/generated.arm64/objects/linux/arm64/release/tools/package/package}"

case "$ARCH" in
	arm64|x86_64) NAME=rmarkdown; PKGARCH="$ARCH"; REQUIRES=haiku ;;
	x86) NAME=rmarkdown_x86; PKGARCH=x86_gcc2; REQUIRES=haiku_x86 ;;
	*) echo "usage: $0 arm64|x86_64|x86 [version]" >&2; exit 1 ;;
esac
case "$VERSION" in
	*-*) ;;
	*) echo "$0: the version needs a revision, as in 1.1.0-1" >&2; exit 1 ;;
esac
PROVIDES_VERSION="${VERSION%-*}"

BINARY="$HERE/dist/$ARCH/RMarkdown"
[ -f "$BINARY" ] || { echo "$0: no $BINARY -- run tools/cross-build.sh $ARCH first" >&2; exit 1; }

FILE="$NAME-$VERSION-$PKGARCH.hpkg"
STAGE="$(mktemp -d "${TMPDIR:-/tmp}/rmarkdown-hpkg.XXXXXX")"
REMOTE="/tmp/rmarkdown-hpkg.$$"
trap 'rm -rf "$STAGE"; docker exec "$CONTAINER" rm -rf "$REMOTE" 2> /dev/null' EXIT

D="$STAGE/root"
mkdir -p "$D/apps" "$D/data/deskbar/menu/Applications" \
	"$D/documentation/packages/$NAME"
cp "$BINARY" "$D/apps/R Markdown"
ln -s "../../../../apps/R Markdown" "$D/data/deskbar/menu/Applications/R Markdown"
cp "$HERE"/README*.md "$D/documentation/packages/$NAME/"
find "$D" -type d -exec chmod 755 {} +
find "$D" -type f -exec chmod 644 {} +
chmod 755 "$D/apps/R Markdown"

# The x86 build also answers for the plain "rmarkdown" an older install may
# have, so an update moves it over instead of keeping both.
EXTRA_PROVIDES=""
REPLACES=""
if [ "$NAME" != rmarkdown ]; then
	EXTRA_PROVIDES="	rmarkdown = $PROVIDES_VERSION"
	REPLACES="replaces {
	rmarkdown
}"
fi

cat > "$D/.PackageInfo" <<INFO
name			$NAME
version			$VERSION
architecture	$PKGARCH
summary			"A Markdown editor that styles the text in place"
description		"R Markdown is a Markdown editor for Haiku that styles the text as you type without hiding the syntax characters, so the document stays readable as plain text. Tables are set in columns and image links show a thumbnail beside the line. A preview window follows the text as you type, and a document can be exported as a self-contained HTML page, with its images linked or embedded, or opened in the web browser. It can also be saved as an A4 PDF with its fonts embedded, Korean included, as text that can be searched and copied, with bookmarks from the headings and clickable links. English and Korean."
vendor			"RENKU"
packager		"RENKU <renku@localhost>"
copyrights		{ "2026 rainygirl" }
licenses		{ "MIT" }
urls			{ "https://github.com/rainygirl/renkuos-rmarkdown" }

provides {
	$NAME = $PROVIDES_VERSION
	app:r_markdown = $PROVIDES_VERSION
$EXTRA_PROVIDES
}

requires {
	$REQUIRES
}
$REPLACES
INFO

docker exec "$CONTAINER" mkdir -p "$REMOTE/root"
COPYFILE_DISABLE=1 tar --no-xattrs --no-mac-metadata -cf - -C "$D" . \
	| docker exec -i "$CONTAINER" tar xf - --no-same-owner -C "$REMOTE/root"
# arm64 packages are zlib-compressed: the arm64 kernel once had trouble
# with zstd heaps. The others keep the tool's default (zstd).
COMPRESSION=
[ "$PKGARCH" = arm64 ] && COMPRESSION="-z zlib"
docker exec "$CONTAINER" sh -c \
	"cd '$REMOTE/root' && '$PACKAGE_TOOL' create -q $COMPRESSION '../$FILE'"
docker cp "$CONTAINER:$REMOTE/$FILE" "$HERE/dist/$FILE"
echo "$HERE/dist/$FILE"
