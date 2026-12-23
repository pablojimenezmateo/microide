# markdown-reading-view Specification

## Purpose
The reading view shows a Markdown document rendered, read-only, beside its
source. This spec fixes how it opens and what it is bound to, which Markdown
it draws and how the rest is shown, how it stays current and follows its
source, what images and links do, its declared size cap, and its cost when it
is not on screen.

## Requirements

### Requirement: The reading view opens beside its source on demand
The Toggle Reading View command, default chord `Ctrl+K V`, SHALL open a reading view of the active Markdown document in the editor group beside the source's group, creating that group when the source's is the only one, and SHALL leave the keyboard in the source. Run again for a document whose view is open, it SHALL close that view. For a tab that is not a Markdown document it SHALL refuse with that reason.

#### Scenario: First toggle with one editor group
- **WHEN** `README.md` is the active tab in the only editor group and the user presses `Ctrl+K V`
- **THEN** a second group holds the reading view of `README.md`, and the caret is still in the source

#### Scenario: Second toggle
- **WHEN** the reading view of `README.md` is open and the user presses `Ctrl+K V` with `README.md` active
- **THEN** the view's tab closes and no other tab changes

#### Scenario: Not a Markdown document
- **WHEN** the active tab is `main.cpp` and the user runs the command
- **THEN** no tab opens and the reason says the reading view is for Markdown documents

#### Scenario: Opening a document does not open a view
- **WHEN** the user opens a note or a Markdown file
- **THEN** only its source tab opens

### Requirement: A reading view is a read-only tab bound to one document
A reading view SHALL be a tab titled with its document's name after a drawn reading-view glyph. It SHALL never show the dirty dot, SHALL never change the document, and SHALL be at most one per document in a project. Closing the last source tab of its document SHALL close the view. A view SHALL be restored with its project's session.

#### Scenario: The source is closed
- **WHEN** the only source tab of `plan` is closed while its reading view is open
- **THEN** the view's tab closes as well

#### Scenario: Checkboxes are display-only
- **WHEN** the user clicks a task-list checkbox in the view
- **THEN** the document's text and its undo history are unchanged

#### Scenario: Restored with the session
- **WHEN** a project is closed with `README.md` and its reading view open in two groups, and is opened again
- **THEN** both tabs are back in their groups and the view shows `README.md`

### Requirement: The view shows the buffer as it is typed
The view SHALL render the document's current buffer, including text that is not saved, and SHALL show an edit without any action by the user. An edit to the source SHALL never wait for the view: when edits arrive faster than the view renders them, intermediate states SHALL be skipped and the view SHALL end showing the latest text.

#### Scenario: Unsaved text
- **WHEN** the user types `## Next steps` into the source and does not save
- **THEN** the view shows a heading `Next steps`

#### Scenario: Fast typing in a long document
- **WHEN** the user types 200 characters quickly into a 1 MB Markdown document with its view open
- **THEN** each character appears in the source within the editor's typing budget, and the view ends showing all 200

### Requirement: The view follows the source's scroll position, one way
When the first visible line of the source changes, the view SHALL scroll so that the block rendered from that line is at its top. Scrolling the view itself SHALL NOT move the source, and the view SHALL keep its own position until the source's first visible line changes again.

#### Scenario: Scrolling the source
- **WHEN** the user scrolls the source so that the line of the heading `Tables` is its first visible line
- **THEN** the view shows the heading `Tables` at its top

#### Scenario: Scrolling the view
- **WHEN** the user scrolls the view with the wheel
- **THEN** the source's scroll position and caret are unchanged

### Requirement: Block structure is drawn
The view SHALL draw ATX and setext headings of levels 1 to 6, paragraphs, bullet and numbered lists with nesting, task-list items with a drawn checked or unchecked box, block quotes with nesting, thematic breaks as a rule, and fenced and indented code blocks. Within a paragraph a single line break in the source SHALL be drawn as a space and a hard line break as a new line.

#### Scenario: A nested list
- **WHEN** the source holds a bullet item with two numbered items indented under it
- **THEN** the view shows the bullet with the two numbered items indented beneath it, numbered 1 and 2

#### Scenario: A task list
- **WHEN** the source holds `- [x] ship` and `- [ ] announce`
- **THEN** the view shows `ship` after a checked box and `announce` after an empty box, and neither shows the bracket characters

#### Scenario: A hard-wrapped paragraph
- **WHEN** a paragraph in the source is broken across three lines of 80 columns
- **THEN** the view shows one paragraph wrapped to the pane's width

### Requirement: Inline formatting is drawn
The view SHALL draw emphasis, strong, strong emphasis and strikethrough as styles, inline code in the code face, links as their text in the link colour, and autolinks and bare `http`/`https` URLs as links. Backslash escapes SHALL show the escaped character, and delimiter characters of drawn formatting SHALL NOT be shown.

#### Scenario: Mixed inline formatting
- **WHEN** the source holds `**bold** and ~~gone~~ and \*literal\*`
- **THEN** the view shows `bold` in the strong weight, `gone` struck through, and `*literal*` with its asterisks

### Requirement: Fenced code keeps the editor's colours
A fenced code block SHALL be drawn in the code face on the code block surface, coloured by the editor's tokenizer for the fence's language when one is named and known, and as plain code otherwise. A code line longer than the pane SHALL wrap.

#### Scenario: A C++ fence
- **WHEN** the source holds a fence tagged `cpp` containing `int main() {}`
- **THEN** the view shows that line with the token colours the editor gives it

#### Scenario: An unknown language
- **WHEN** a fence is tagged `mermaid`
- **THEN** its content is shown as plain code, unchanged

### Requirement: Tables are drawn as tables
A pipe table SHALL be drawn as rows and columns with a distinct header row, hairline rules and the column alignment its delimiter row asks for. A table wider than the pane SHALL share the pane's width between its columns and wrap text inside the cells. Cell text SHALL take inline formatting.

#### Scenario: Alignment
- **WHEN** a table's delimiter row is `| :-- | --: |`
- **THEN** the first column's cells are left-aligned and the second's right-aligned

#### Scenario: A table wider than the pane
- **WHEN** a three-column table's widest row needs 200 columns and the pane has 80
- **THEN** the table is 80 columns wide and the long cells wrap inside their columns

### Requirement: What is not drawn is shown as it was written
Raw HTML, entities, math, footnote syntax and any construct this capability does not name SHALL be shown as their source text. A front matter block at the start of the document SHALL be shown as a dim code block. No part of the document SHALL be left out.

#### Scenario: Raw HTML
- **WHEN** the source holds `<details><summary>More</summary>text</details>`
- **THEN** the view shows that line as text, tags included

#### Scenario: Front matter
- **WHEN** a note written by another program starts with a `---` front matter block
- **THEN** the view shows the block as a dim code block above the first paragraph

### Requirement: Text wraps to the pane in the app's faces
The view SHALL use the faces the app already loads: prose and code in their existing faces, headings set apart by weight and by two larger size steps for levels 1 and 2. All content SHALL wrap to the pane's width at word boundaries where there is one; the view SHALL have no horizontal scrolling.

#### Scenario: The pane is narrowed
- **WHEN** the user drags the divider so the view's pane goes from 100 to 40 columns
- **THEN** every paragraph, list item, quote, code line and table fits in 40 columns and nothing is cut off

### Requirement: Local images are drawn inline
An image whose destination resolves to a readable local file of a supported raster format, inside the document's own tree, SHALL be drawn at that place, scaled down to the content width when wider and never scaled up. Until an image is ready the view SHALL show its alternative text as a placeholder, and the view SHALL stay scrollable and current meanwhile.

#### Scenario: An attached screenshot
- **WHEN** a note holds `![](attachments/pasted-20261212-140327.png)` for a 1600 px wide image and the pane's content width is 800 px
- **THEN** the image is drawn 800 px wide with its aspect ratio kept

#### Scenario: A small image
- **WHEN** an image is 64 px wide and the content width is 800 px
- **THEN** it is drawn 64 px wide

#### Scenario: A large image is still decoding
- **WHEN** the view is opened on a document whose first image takes a second to decode
- **THEN** the text is shown at once with the image's alternative text in its place, and the image replaces it when ready

### Requirement: The view never fetches
The view SHALL NOT make a network request and SHALL NOT ask a host for a file. An image whose destination is a web URL, an image of a remote project's file, an image in a format or size that cannot be decoded, and an image that is missing SHALL each be shown as a link carrying the alternative text or the destination.

#### Scenario: A badge in a README
- **WHEN** a README holds `![build](https://example.com/badge.svg)`
- **THEN** the view shows the link `build`, and no network request is made

#### Scenario: A remote project's document
- **WHEN** the reading view of a remote project's `docs/design.md`, which embeds `diagram.png`, is open
- **THEN** `diagram.png` is shown as a link and no request for it crosses the wire

#### Scenario: A missing file
- **WHEN** an image's destination names a file that does not exist
- **THEN** the view shows its alternative text as a link and reports no error

### Requirement: Links open what they point at
Clicking a link SHALL: open a web or mail URL through the desktop, as terminal links do; scroll the view to the heading for a `#heading` link; open a Markdown or other text file as an editor tab, at the line when the destination ends in `:line`, `:line:column` or `#Lline`; and open any other local file with the desktop's default program. A link SHALL show the pointing hand and its destination while hovered.

#### Scenario: A heading link
- **WHEN** the user clicks `[jump](#tables)` in a document with a heading `Tables`
- **THEN** the view scrolls so that heading is at its top

#### Scenario: A link to another document
- **WHEN** the user clicks `[guide](docs/guide.md)` in a project's README
- **THEN** `docs/guide.md` opens as a source tab in the source's group

#### Scenario: An attached PDF
- **WHEN** the user clicks `[spec.pdf](attachments/spec.pdf)` in a note's view
- **THEN** the desktop's default program for PDFs is started with that file and microide keeps running

### Requirement: A link never starts a program
A link to a local file that is a program (it has an execute bit, or it is a launcher, an installer or a Windows or Java executable) SHALL NOT be handed to the desktop, and clicking it SHALL say so. A folder is no program: the desktop opens it.

#### Scenario: A link to a program
- **WHEN** a cloned repository's README holds `[setup](tools/installer.AppImage)` and the user clicks it in the reading view
- **THEN** nothing is started and a status message says a link does not start programs

### Requirement: Ctrl+click in the source follows a link as the view does
Ctrl+click on a link in a Markdown source buffer (an inline link or image, an autolink, a bare web or mail URL, or a reference definition) SHALL do what clicking that link does in the reading view, through the same resolver, and SHALL never start a program; a heading link moves the caret to the heading. Where a definition provider serves the buffer, Ctrl+click on a file or heading link SHALL go to the definition instead; a web or mail URL still opens. The link SHALL be found when the user clicks, never while typing or painting.

#### Scenario: A document link in the source
- **WHEN** the user Ctrl+clicks `[guide](docs/guide.md)` in a README's source and no definition provider serves Markdown
- **THEN** `docs/guide.md` opens as a source tab

#### Scenario: Plain text
- **WHEN** the user Ctrl+clicks a word that is not part of a link and no definition provider serves Markdown
- **THEN** nothing opens and the caret moves to the click

### Requirement: Relative links resolve against the document, and a project note's against the project too
A relative destination SHALL resolve against the folder of the document. In a note, a destination that names no file in the notes folder SHALL resolve against the root of the project open in the window when that project is local, so a note can point at project code; nothing links a note or a folder to a project. A destination that resolves outside the document's own tree (the whole notes folder for a note, the project root for a project file) SHALL NOT be opened or drawn, and clicking it SHALL say so.

#### Scenario: A code link in a project note
- **WHEN** the folder `taskflow` holds a note with `[parser](src/Parse.cpp:42)`, the local project taskflow is open, and the user clicks the link
- **THEN** taskflow's `src/Parse.cpp` is open in the editor with the caret on line 42

#### Scenario: A code link in a General note
- **WHEN** the same note's link is clicked while another project, without `src/Parse.cpp`, is open
- **THEN** nothing opens and a status message says the file was not found

#### Scenario: A link between folders
- **WHEN** a note in `Work` holds `[ideas](../General/ideas.md)` and the user clicks it
- **THEN** `General/ideas` opens

#### Scenario: A link that climbs out
- **WHEN** a note holds `[keys](../../../../.ssh/id_ed25519)` and the user clicks it
- **THEN** nothing is opened and a status message says the link points outside the notes

### Requirement: A document over the cap is not rendered
A document larger than the reading view's declared size cap SHALL NOT be rendered: the view SHALL show one line saying the document is too large for the reading view, in the normal text tone. The cap SHALL be documented with the performance budgets.

#### Scenario: A generated 40 MB Markdown file
- **WHEN** the user toggles the reading view on a Markdown file larger than the cap
- **THEN** the view's tab shows the one-line message and the source stays as responsive as without the view

### Requirement: A view that is not on screen costs nothing
A reading view whose tab is not the visible tab of its group SHALL NOT parse, lay out or decode anything; it SHALL catch up when shown. With a view on screen and nothing changing, a frame SHALL derive no damage from it and nothing SHALL wake on its behalf. Closing the last reading view SHALL release what the views allocated, heading faces included.

#### Scenario: Typing with the view in a background tab
- **WHEN** the reading view of a document is open but another tab is in front of it in its group, and the user types in the source
- **THEN** no render of the view is started, and switching to the view's tab shows the current text

#### Scenario: Idle with a view on screen
- **WHEN** a reading view with images is on screen and nothing changes
- **THEN** a settled frame derives no damage and the process is not woken for the view

#### Scenario: Projects that never open a view
- **WHEN** a session never toggles a reading view
- **THEN** no Markdown block is parsed, no heading face is loaded and no image is decoded for one

### Requirement: A code block can be copied or pasted into the terminal
A code block in the reading view (not the front matter) SHALL begin with a row that shows two plain text actions at its right, always shown: Copy, and Paste to terminal. Copy SHALL put the block's lines on the clipboard. Paste to terminal SHALL type them into the running terminal through the terminal's paste, so a shell that brackets pastes takes them as one paste, and SHALL reveal the terminal. Neither SHALL add a final newline, and a blank line ending the block SHALL be left out, so nothing runs before the user presses Enter. With no terminal running, Paste to terminal SHALL be shown unavailable, and a click SHALL say "No terminal is running to take the code". The actions SHALL cost nothing while the view is idle, and are listed by the control channel's `ui` query as `button:markdown/<group>/code/<block>/copy` and `/paste`.

#### Scenario: Pasting a two-line block
- **WHEN** the user clicks Paste to terminal on a block of `echo one` and `echo two` while a terminal runs
- **THEN** the terminal receives both lines and no line break after `echo two`, and the clipboard is untouched
