# An app process and its screens

An app is an Atto process. It can have any number of actors, and how it divides its work
between them is its own business. It talks to the host in lines of text: the app prints
lines, and the host writes lines to the app's input. `include/attoxp_process.h` is the
host's side. It needs no Atto runtime, so a test can play the app.

A line that starts with `axp1` and a tab belongs to this protocol. Any other line is
something the app printed, and goes to the log. Parts are separated by tabs. Inside a part,
`%` is `%25`, a tab is `%09`, a line feed is `%0A` and a carriage return is `%0D`; any other
`%` code is an error. Whole numbers have no plus sign and no leading zeros.

## From the app

| Line | Meaning |
| --- | --- |
| `axp1 open NAME TITLE` | Open a screen. If it is open already, bring it to the front. |
| `axp1 show NAME NUMBER NODES` | What the screen looks like now. |
| `axp1 close NAME` | Close a screen. |

A screen's name has 1 to 64 bytes. At most 16 screens are open at once.

`NUMBER` is the event that this view answers, or 0 if it answers none, for example because
a download finished.

| Node | Meaning |
| --- | --- |
| `text TEXT` | A label. |
| `button NAME ROW LABEL` | |
| `switch NAME ROW 0` or `1` | |
| `slider NAME ROW VALUE MIN MAX` | |
| `field NAME ROW LABEL TEXT` | One line that the user can edit. |
| `row COUNT`, `column COUNT` | The next COUNT nodes, next to or below each other. |

The screen itself is a column. A view has at most 127 nodes and 16 fields, and a text has at
most 512 bytes. A field's label has at most 235 bytes. Its text has at most 256 bytes and no
control characters.

`NAME` and `ROW` together name a control, and no other control of the view may have the same
pair. `ROW` tells the controls of a list apart. Use a number that stays with the item, not
its position: otherwise a control changes its meaning when an item above it goes.

## To the app

| Line | Meaning |
| --- | --- |
| `axp1 NUMBER SCREEN opened` | The screen is there. Answer with its first view. |
| `axp1 NUMBER SCREEN pressed NAME ROW` | A button or a switch. |
| `axp1 NUMBER SCREEN entered NAME ROW` | Enter in a field. |
| `axp1 NUMBER SCREEN picked NAME ROW VALUE` | A slider, when the user lets go. |
| `axp1 NUMBER SCREEN typed NAME ROW TEXT` | All of a field's text. |
| `axp1 NUMBER SCREEN closed` | The screen is gone. |

Numbers start at 1 and only rise, over all screens. Some are left out.

`closed` always comes when a screen goes, no matter if the app or the user closed it. An app
that asks for a screen the host can't open gets `closed` without `opened`. When the process
ends, the host closes every screen.

A switch and a slider go back to the app's last value until the app shows another one.

## Slow answers

The user doesn't wait for the app, so a view can be older than what the user did last.

- **Typing.** A field's text in a view counts only if the view answers the newest `typed`
  event of that field or a later event. Otherwise the user's text stays. With 0, the view
  counts as an answer to the newest event the app has answered so far.
- **The same text** changes nothing. An app that repeats what it was told never disturbs the
  cursor or a word that an input method is still working on.
- **Old views** are dropped: one that answers an older event than an earlier view did, one
  for a screen that is gone, and one from before the screen was closed and opened again.
- **Pressing** means what the user saw. A control that gets another name or row becomes a
  new widget, so a click that is under way can't land on the control that took its place.
- An app that reads slowly gets only the newest text of a field, unless the user did
  something else in between.

One case isn't solved: if the user goes on typing after pressing a button that clears the
field, and the app hasn't answered yet, the old text stays in front of the new letters.
Nothing that was typed is lost. An app normally answers in about a millisecond.

## Data and ending

The host gives the app one folder for its data, such as `Application Support` on macOS. The
app reads and writes files there with `std.fs`, and can reach nothing else. Save after each
change: a phone may end an app at any time without telling it.

When the user quits, the app first gets the events that wait and then the end of its input.
It has 2.5 seconds to save and return from `main`. After that it is stopped.

## Mistakes in the app

A wrong view stops its screen with an error, and the log says what was wrong and at which
node. Other screens go on, and the stopped one can still be closed. A wrong `open` or an
unknown line is logged and ignored. A line has at most 1 MiB.

If the app doesn't read its events, 1 MiB of them wait. After that, buttons do nothing and
fields keep their text until there is room.
