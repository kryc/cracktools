# Shared status renderer

`cracktools::StatusLine` registers named fields in a private `std::map` and renders
them in registration order. Each field has a stable key, full name, abbreviation,
typed value, format, unit, precision, and visibility. Registration returns a
stable, object-local handle; use handles for frequent numeric updates.

The class supports compact/full labels and automatic/integer/number/SI/bytes/
percentage/rate/text formats. Counts retain their integer precision; owned text
survives temporary strings. Rates use SI scaling with a unit such as `words` to
produce `2.0k words/s`. Byte formatting supplies binary units. Applications
calculate rates, totals, and percentages themselves. Unset/hidden fields are
omitted, and `ClearValues()` prevents stale fields from carrying into a new stage.

`SetPrefix()` changes the stage and forces the next refresh. `Update()` formats
only when the configurable throttle interval has elapsed (200 ms by default);
`Update(true)` forces final snapshots. `End()` closes an active line exactly once.
`Message()` ends the status line before printing a diagnostic, even if updates
are disabled. ASCII control bytes in labels/values are replaced with spaces.

Output is a non-owning `std::ostream&`, defaulting to stderr; it must outlive the
status object. Updating mode uses carriage returns and tail-clearing spaces,
without ANSI assumptions. Lines mode emits ordinary newline-terminated log
snapshots. Disabled mode emits no updates. Applications explicitly choose modes;
there is no implicit TTY detection or global output policy.

All registration, mutation, and rendering happen on one owner thread. Workers
keep their own local/atomic counters and publish aggregate snapshots; there are
no per-word status locks or background refresh threads. A clock can be injected
for deterministic throttle tests.

Initial clients are wordlist (full labels and stages) and wordlistfilter (compact
filter counters). Both retain output-file-only live status. Other applications
can adopt the renderer incrementally without changing their processing engines.