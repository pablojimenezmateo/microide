# Design

## Context

The Host view is a host-owned contextual sidebar view. `RemoteHostService`
builds its rows once per activity push (`BuildHostActivityRows`) as generic
`SidebarItem`s, and `SidebarListPaint` draws them: label on the left, detail
after it at a fixed 62 % split, both truncated. The server samples `/proc` only
for an activity request or while a connection is subscribed
(`activity/subscribe`, 2 s cadence), and reports the server's own figures and
each terminal's and process's subtree.

## Goals / Non-Goals

**Goals:**
- The host's CPU, memory and disk are readable at a glance.
- A row's figures are never the part that gets cut off, and line up in columns.
- No new cost while the view is hidden; negligible cost while shown.
- A background remote project's connection is one hover away.

**Non-Goals:**
- No history or sparklines: that needs retained samples and a new surface.
- No per-core rows, load average, swap or network: three meters answer "is the
  box in trouble"; the rest is `htop`'s job.
- No new sidebar surface or custom paint path for this view.
- No protocol version bump.

## Decisions

**The host's figures come from two small reads per sample.** `HostActivity`
reads the first line of `/proc/stat` (aggregate jiffies; idle + iowait are not
busy) and `MemTotal` / `MemAvailable` from `/proc/meminfo`, 1 KiB each. CPU
share is the difference against the previous sample as a permille of *all* CPUs,
not available on the first sample or when the counters do not advance.
`MemAvailable` rather than `MemFree`, since free memory on a healthy Linux box
is near zero. Alternative considered: `sysinfo(2)` -- no `MemAvailable`, and the
load average is not a share.

**One Disk row per filesystem, not per workspace.** The server already runs one
`statvfs` per workspace; it now also reports the mount point (walking parents
while `st_dev` is unchanged), only in activity replies. The client groups
workspaces by mount point and shows the first of each. Alternative: report
`st_dev` -- not meaningful to a user when two disks need telling apart.

**Figures at the right edge, as a property of the row.** `SidebarItem` gains
`detail_trailing` (the detail is drawn whole at the right edge; the label takes
what is left) and `meter` (a permille and a level, drawn between label and
detail when at least 24 px remain). Rows pad their figures to fixed column
widths with spaces, which works because the UI font is monospace -- no column
model in the list. Both fields are part of the row's damage fingerprint.
Alternative considered: a dedicated Host surface with its own layout -- a second
list implementation (hover, selection, scrolling, damage) for one view.

**Rows say what is unusual.** `1 client`, `native`, `pid 123` and `running`
describe the normal case and pushed the figures off the row; they are dropped
from the view (the pid and the rest remain in `microide-server status` and
`--json`). What remains is `no tab`, `exited`, `kept <age>`, `no client`,
`polling`, and a dimmed row for a workspace this window does not hold.

**Three flat colours, as `htop` does it.** A meter is one filled rectangle in
green, yellow or red (`diff_added`, `diagnostic_warning`, `diagnostic_error` of
the theme -- the colours the project home's connection stages already use), on a
dim track. No gradients, no segments, no animation. The level is decided where
the figure is known (`CpuPressure`, `MemoryPressure`, `DiskPressure` in
`ServerStatusText`) and travels on the row; paint maps it to a colour. Red is the
existing "low" rule for a disk, so the view and `microide-server status` agree
on when a disk is in trouble; yellow comes earlier, at a fifth free. The bar's
length says the same thing as its colour, so colour is never the only signal.
Alternative considered: `htop`'s text bars (`[|||||    ]`) -- a filled rectangle
is cheaper to draw than the glyphs and reads the same.

**Disk reads as memory does: used of total.** `858 / 935 GB`, so the host's
totals are on screen for all three figures (16 cores, 61.0 GB, 935 GB) and the
three rows parse the same way.

**The tab tooltip reuses the home page's status.** `RemoteStatusSummary` joins
the project's `remote_status` stages with the shared hint separator and adds the
detail line; the strip's fingerprint includes `remote_status_revision`, and a
status change of a background project asks for a frame while a tooltip is shown.
Tooltips become multi-line (`BuildTooltipLayout`, `CardPaint::Tooltip`), which
also makes the existing "A terminal printed or rang since you left" note a line
of its own as its `\n` always intended.

## Risks / Trade-offs

- An older server reports no host figures → the view shows the host row, server
  and groups with no meters; no error.
- Space-padded columns assume a monospace UI font → that is the app's only UI
  font; a proportional one would need a column model in the list.
- A container's `/proc/meminfo` may show the node's memory rather than the
  cgroup's limit → reported as read; cgroup accounting is out of scope.
