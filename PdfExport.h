/*
 * PdfExport -- lays a Markdown document out on A4 pages and writes it as a
 * PDF, with the system's fonts embedded as outlines (see PdfWriter.h).
 *
 * Distributed under the terms of the MIT License.
 */
#ifndef PDF_EXPORT_H
#define PDF_EXPORT_H

#include <SupportDefs.h>


struct pdf_export_options {
	const char*		title;			// the document's Info title
	const char*		directory;		// relative image paths start here
	const char*		language;		// "ko", ... or NULL
	const char*		imageWord;		// "image", in the UI language
	const char*		missingWord;	// "not found"
};

status_t pdf_export(const char* text, size_t length, const char* path,
	const pdf_export_options& options);

#endif	// PDF_EXPORT_H
