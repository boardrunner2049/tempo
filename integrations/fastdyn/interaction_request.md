# Request: generic native co-simulation interaction boundary

Target: FastDyn core/runtime SDK maintainers. This is a proposed API request,
not a claim that the capability is implemented. Prepared against FastDyn
`936621b` and the SDK in `include/fastdyn_runtime.h`.

## Problem and integration gate

The existing native budget client proves positive deadline grants, observed
STOP/reached times and absolute retargeting. It has no modeled-input operation.
A virtual GPIO callback can observe guest time and read/write registers, but
there is no SDK contract to suspend an interaction, expose its original tag to
an external coordinator, and resume after timestamped input application.
`qemu_plugin_pause_vm` and exact-budget configuration alone do not establish
that contract from a vCPU callback; the existing vCPU stop path is asynchronous.

The existing world plugin also owns its model's advancement inside GPIO/ADC
callbacks. Using it unchanged alongside a separately scheduled plant would
create two owners of plant time. A second Python polling loop, guest-memory
patching or a fake connection delay would not repair this.

The required demonstration is a real firmware actuator write routed through an
independently scheduled plant to a second firmware's sensor input, preserving
original timestamps and instruction-count timing. Closed-loop operation needs
a genuinely safe finer execution boundary or coordinated interaction suspension;
opaque mutual zero-lookahead participants cannot simply be advanced in order.

## Proposed generic contract

Names are provisional; ownership belongs to FastDyn, independent of Tempo.

- A versioned native interaction descriptor with stable channel, kind, payload
  bounds and observation-versus-synchronization behavior, registered at setup.
- A native callback operation to publish a timestamped occurrence. An observing
  occurrence records without stopping. A synchronizing occurrence suspends guest
  execution at the actual boundary until released by its sole coordinator.
- A token for the suspended boundary, including run epoch, guest tag and unique
  operation ID. No guest instruction or relevant device/timer action may pass
  that boundary before completion is acknowledged.
- Timestamped input application while suspended, through a registered device or
  virtual handler. Define pre-instruction versus post-instruction phases and
  same-time reaction ordering. Inputs must never be installed in advance of
  their guest-local time.
- Resume/absolute-deadline replacement that works after an interaction stop,
  without adding a new interval to an old cumulative budget.
- A transport-independent bounded effect batch and covered completion record:
  outputs must be accounted for before reached/bound reports take effect.
- Explicit errors for unsupported callback threads, unrepresentable boundaries,
  overshoot, duplicate/stale requests, endpoint loss and full buffers.

Feature-specific GPIO/ADC bindings and the Tempo adapter stay outside core.
Configuration remains TOML processed through registered plugin preparation and
artifacts. No per-instruction Python processing and no arbitrary physics solve
on sensor reads. Existing function virtuals and MMIO device handling remain
separate interfaces. Firmware restoration is not implied by this capability.

## Acceptance evidence requested with the capability

1. A vCPU-triggered interaction before a granted deadline freezes at its observed
   original time; no later guest/device effect leaks before release.
2. Apply input at that tag, complete same-time reactions, and resume to a replaced
   absolute deadline without overshoot or residual-budget extension.
3. Repeat with the main-loop timer and vCPU paths, including multiple occurrences
   and equal payloads at one time, while observational-only hooks add no stops.
4. Register an input-dependent interaction; ensure upstream promises cannot hide
   an earlier newly enabled output.
5. Exercise stale epochs/tokens, malformed payloads, worker death, reset/recreate,
   cleanup, and persistent worker reuse. Report actual guest times.
6. Demonstrate the repository GPIO/ADC workload against one externally owned
   plant, then two firmware instances with an actuator/plant/sensor causal trace.

## Separate plant prerequisite

FastDyn's pinned `tools/world` submodule (`6ad41ba06a19e6a5151df1502f567837ba5d46d3`)
was fetched for inspection. Its RLC C fixture declares shortened FMI function
signatures, including `fmi3InstantiateCoSimulation` and
`fmi3EnterInitializationMode`. It must not be passed to Tempo's official FMI-3
loader as though those signatures were compatible. The plant integration must
use a conforming FMU or the world library's own documented native API, with one
advancement owner and an independent physical-state oracle.

## Why this is a separate request

FastDyn `docs/CodingConventions.md`, §1.2 states:

> If a feature needs a new generic capability (an SDK call, a lifecycle hook, a
> loader behavior), you **must** request it from the core maintainers as a
> separate, generic change. It must not be smuggled into a feature PR.

No issue or message has been sent to maintainers. This document is the concrete
request prepared for review; it does not change the advertised adapter capabilities.
