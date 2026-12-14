# Model results and runtime failures

Native event adapters can advertise `TEMPO_FEATURE_MODEL_RESULTS` and report a
terminal model outcome with `tempo_report_result`. This is an additive V2
capability/API extension; existing descriptor layouts and feature bits retain
their meanings. The event reference policy and local Time Warp policy support
it. Numerical/hybrid/periodic policies, event hierarchy, enclosing scopes and
worker transport do not yet implement this result profile. Unsupported policies
reject the capability before executing events.

There are two report kinds:

| Kind | Code | Meaning |
| --- | --- | --- |
| `TEMPO_MODEL_ASSERTION` | Positive model-defined integer | This modeled path fails an assertion. Abort the run if that result commits. |
| `TEMPO_MODEL_FINISHED` | Zero | This LP has no further valid relevant input after this result commits. |

Call the service once, at the end of an event reaction, then return `TEMPO_OK`.
An adapter may emit effects before reporting. Another report or a subsequent
emission is a contract violation. Report text is copied immediately, retains its
full length, and is bounded by the runtime payload limit. Missing storage,
embedded NUL, invalid kind/code and oversized text fail explicitly. The committed
record adds a convenience trailing NUL. A diagnostic may be shortened to fit the
runtime error buffer, but the owned result text is not silently truncated.

A negative callback return always remains an immediate failure. Reporting an
assertion does not turn a subsequent IO/allocation/contract error into a deferred
model result. Ignoring a failed reporting/emission operation poisons the runtime,
just as ignoring an ordinary emission failure does. This separates modeled
assertions from failures that invalidate the execution machinery.

## Provisional handling

Time Warp retains a report with its event execution token and accounts its bytes
in the retained history budget. The report is accessible to a policy through
`tempo_execution_result`; it is not available through committed result accessors.
The LP pauses subsequent forward events while its terminal report is provisional.
Transport, cancellation, other LPs and GVT continue.

An earlier input or cancellation can restore the LP checkpoint, including the
terminal flag. Rollback releases the invalidated result with its execution token,
cancels emitted effects normally and replays valid retained inputs. Neither a
false assertion nor a provisional finished result permanently stops that LP.
Snapshots never erase newly acquired input/cancellation knowledge.

Only reports on events strictly below proven GVT commit. Committed reports enter
`tempo_runtime_result_count` / `tempo_runtime_result` in global semantic event
order. For an assertion, publication stops at that event's semantic key and the
runtime returns `TEMPO_ERR_PARTICIPANT` with the model code, participant, tag and
message. Later speculative events/results are not exposed merely because GVT is
numerically beyond them. Earlier committed records remain available for review.

A committed FINISHED report closes that LP. A later noncanceled input before the
run's end is a diagnosed model contract failure naming the LP and tags. Such an
input is never silently dropped. Events at the half-open end remain unexecuted.
Other LPs can finish relevant work, including effects emitted before the terminal
report. A terminal report does not destroy its participant or receipt knowledge.

Under the event reference policy, a valid report commits with the event reaction.
Assertions therefore fail immediately at that already-safe boundary. The adapter
uses the same API and source under both policies.

## Ownership and observation

Execution tokens own provisional result copies. The runtime owns committed
copies until reset or destruction. Accessors borrow those records; callers must
not free them. Reset clears result records together with participant, history and
transport state. Failure cleanup releases pending report text and checkpoints.

Diagnostic `MODEL_ASSERTION` and `MODEL_FINISHED` observations include cause,
participant, logical tag and the attempt ID for provisional reports. The
corresponding Python `ModelResultKind`, `Feature` and `ObservationKind` enums and
CFFI declarations match the installed headers. Tracing does not decide whether a
result commits or fails.

Run `meson test -C build results --print-errorlogs`. Tests cover a false
provisional assertion that disappears after rollback, provisional FINISHED
followed by corrected replay, genuine committed assertion under both policies,
withholding later semantic output, callback IO failure after a report, malformed
and duplicate reports, emission after reporting, caller-buffer lifetime,
trace parity, reset/repeat and unsupported-policy rejection.
