# What macOS does with PDFs out of the box

Research from 2026-11-10 in Apple's guides (Preview, Finder, Quick Look, Image Capture). Nothing
was tried on a Mac. Items marked *(unconfirmed)* did not come from an Apple page. It is a baseline
for a possible PDF tool in Canivete ([#14](https://github.com/henriquevlopes/canivete/issues/14)); no decision yet. Moved here from Henri's Notion notes on
2026-12-17.

Main sources: [Preview User Guide](https://support.apple.com/guide/preview/welcome/mac) and
[Quick Actions in the Finder](https://support.apple.com/guide/mac-help/use-quick-actions-in-the-finder-on-mac-mchl97ff9142/mac).

## View (Preview)

- Several PDFs in one window or in tabs.
- Sidebar with thumbnails, contact sheet, table of contents (if the PDF has one), highlights and
  notes.
- Continuous scroll, single page, two pages. Zoom, zoom to selection, magnifier.
- Go to page, page bookmarks, slideshow.
- Inspector: size, author, keywords, encryption and permissions, list of annotations.
- Lock the file against changes; revert to earlier versions.
- Quick Look (Space in Finder): view the PDF and open markup tools without opening an app.

## Pages

- **Extract:** drag sidebar thumbnails to the desktop to make a new PDF with only those pages.
  There is no Split or Extract command.
- **Merge:** drag thumbnails from one PDF into another's sidebar, or drag a whole file from Finder.
- **Reorder:** drag thumbnails. **Delete:** select thumbnails, press Delete.
- **Rotate:** one or more selected pages, left or right.
- **Insert:** blank page or pages from another file (Edit > Insert).
- **Crop:** rectangle selection > Crop (one page).
- Insert a scan from iPhone/iPad *(unconfirmed in Preview)*.

## Sign

- Create a signature by drawing on the trackpad, holding a paper signature to the camera, or
  signing on an iPhone/iPad screen.
- Saved, synced over iCloud between Macs, can be deleted. Place it by dragging and resizing.
- Also in Quick Look markup and Finder Quick Actions.
- No certificate-based digital signature *(unconfirmed)*.

## Forms

- Click a field and type.
- If the PDF has no real fields: a fill bar with a text box to type over the page.
- Autofill from the user's contact card (name, address, …).
- Cannot create or edit form fields.

## Annotate (markup bar)

- Text box, note, speech bubble. Highlight, underline, strike through.
- Shapes, arrows, freehand (a loose stroke turns into a clean shape). Loupe over part of a page.
- Stroke and fill colours, line and text style. Author name on notes (can be turned off).
- Annotate from iPhone/iPad with Apple Pencil (Continuity Markup).
- "Flatten" annotations so they can't be edited: Print > Save as PDF.

## Redact

- Redaction tool: selected text is removed for good when the document is closed.
- Table-of-contents entries that point to that text are not removed.
- Redacting images or free areas *(unconfirmed)*.

## Text and search

- Search (exact phrase or any word), results by relevance or page order.
- Select and copy text; Option + drag selects a column. Copy part of a page as an image.
- OCR for scanned PDFs *(unconfirmed: Apple only documents it for images)*.

## Security

- Password to open. Owner password with permissions: print, change, copy text, annotate.
- Change permissions later (File > Edit Permissions).

## Size, export and conversion

- Reduce file size (File > Export > Quartz Filter > Reduce File Size), lossy.
- Manual options: linearised PDF, optimise images for screen, save images as JPEG.
- Colour filters (black and white, sepia).
- Export to image formats (exact list *unconfirmed*: JPEG, PNG, TIFF, HEIC).

## Create PDFs

- **Print to PDF** from any app (Cmd+P > PDF > Save as PDF), also straight to Mail. Selected pages
  only, several pages per sheet, scale.
- **Finder:** select images > right-click > Quick Actions > Create PDF (in selection order). Other
  Quick Actions: rotate and markup without opening an app.
- Scan to PDF (Image Capture); with a document feeder, many pages go into one file.
- Scan with the iPhone camera straight to the Mac (Continuity Camera).

## Automation

- PDF actions in Shortcuts and Automator: create PDF, split into pages, extract text, join pages,
  watermark (exact action names *unconfirmed*). They can be added to Finder's right-click menu as
  Quick Actions.

## What macOS does not do out of the box

- Edit existing text or images in a PDF.
- A dedicated split/extract command (only dragging thumbnails).
- OCR that makes a scanned PDF searchable *(unconfirmed)*.
- Create form fields. Certificate-based digital signatures.
- Batch operations outside Shortcuts and Automator.
- Page numbers, headers and footers; watermark only through Automator.
- Compare files, convert to PDF/A *(unconfirmed)*.
- Apple Intelligence features for PDFs (summarise, …): no Apple source found.
