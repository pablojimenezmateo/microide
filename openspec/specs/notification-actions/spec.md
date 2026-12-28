
## Purpose

Define notification rows that carry inline action buttons (each an ActionId plus arguments, never a closure) and how they are dismissed.

## Requirements

### Requirement: Notification rows carry inline action buttons
A notification row SHALL carry zero or more actions, each a label plus an `ActionId` with arguments, rendered as inline buttons on the row in the style of VS Code's notification toasts. Actions SHALL be host-owned data, not closures, so plugins and the control channel can name them and a row survives being re-keyed. Labels and button geometry SHALL be composed in `RenderViewModelBuilder`; the render translation unit SHALL only draw them.

#### Scenario: A formatter failure offers Show Output
- **WHEN** a format-on-save formatter fails
- **THEN** the warning row shows a `Show Output` button that opens the formatter's output channel when clicked

#### Scenario: A sticky row's actions update in place
- **WHEN** a keyed sticky row is reposted with a different action set
- **THEN** the row's buttons change without the row moving or duplicating

### Requirement: Actions are reachable by pointer, keyboard and control channel
Clicking a button SHALL dispatch its action through the normal action executor and, unless the action says otherwise, dismiss a transient row. The focused notification's actions SHALL be reachable from the keyboard. The control channel SHALL list a row's actions and invoke one by label or id.

#### Scenario: Invoking an action from the control channel
- **WHEN** an agent invokes the `Reconnect` action of the connection row through the control channel
- **THEN** the same action runs as when the button is clicked

### Requirement: Rows with actions do not expire under the user
A transient row that carries actions SHALL stay up while the pointer is over it, and SHALL use a longer default lifetime than a plain row.

#### Scenario: Hovering a toast keeps it
- **WHEN** the pointer rests on a transient row with a button past its normal expiry
- **THEN** the row remains until the pointer leaves

### Requirement: A failure is reported once
A failed operation SHALL produce one notification: a sentence saying what did not happen and why, with at most two plain text actions and no filled button, one of which SHALL be `Details` when the operation wrote to an output channel. Writing to an output channel SHALL NOT open or focus its panel tab. A state that persists (a host link down, a file changed on disk, a stale merge) SHALL be a banner or a status-bar segment and SHALL NOT also be a notification.

#### Scenario: Push with no remote
- **WHEN** `git push` fails because the repository has no remote
- **THEN** one error notification reads that the push failed because there is no remote, with `Add Remote…` and `Details`, and the Git output tab stays closed until `Details` is pressed

#### Scenario: Info notifications expire
- **WHEN** an info notification without actions is posted
- **THEN** it dismisses itself after 4 s

### Requirement: A state row that does not fit waits
At most three sticky rows SHALL be shown at once, so that the stack stays inside the window. A sticky row posted beyond that SHALL wait and SHALL be shown when a shown one goes away: the most serious tone first, then the one that waited longest. A waiting row more serious than a shown one SHALL take the place of the least serious shown row, which waits in its turn; a row under the pointer or with the keyboard focus SHALL keep its place. A waiting row SHALL follow its keyed updates and its dismissal like a shown one. The control channel SHALL list the waiting rows after the shown ones.

#### Scenario: A refused save with three state rows up
- **WHEN** the host refuses a save while a reminder and two sync rows are shown
- **THEN** the error saying the file cannot be saved is shown at once and the reminder waits, coming back when one of the others goes away

### Requirement: A dismiss action runs only when the user closes the row
A row MAY carry one dismiss action, an `ActionId` with arguments like a button's. It SHALL run when, and only when, the user closes that row by hand: its close button, or the close key while the row has the focus. It SHALL NOT run when the row expires, is dismissed by its key, waits because too many sticky rows are up, is cleared, or is replaced by a keyed update; a keyed update SHALL replace the row's dismiss action with the new request's. Pressing one of the row's buttons SHALL run that button's action and not the dismiss action.

#### Scenario: A note reminder closed by hand
- **WHEN** the user closes the toast of a rung note reminder with its close button
- **THEN** the reminder counts as seen, and its attention dot and rail count go away

#### Scenario: The same toast dismissed by its key
- **WHEN** the reminder is snoozed, which dismisses its toast by key
- **THEN** the dismiss action does not run
