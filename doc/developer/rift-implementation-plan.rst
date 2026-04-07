RIFT Implementation Plan (RFC 9692 / RFC 9719)
==============================================

This document tracks an incremental implementation of RIFT in FRR.

Phase 1: Daemon and Integration Scaffold
----------------------------------------

- Create `riftd` daemon binary and VTY socket wiring.
- Integrate `riftd` in `configure.ac`, top-level build files, `vtysh`, and service scripts.
- Add a basic operational CLI probe (`show rift status`).

Validation:

- Build-time: daemon compiles and links.
- Runtime: daemon starts, registers VTY socket, responds to `show rift status`.

Phase 2: Protocol Wire Format and Packet IO (RFC 9692 Sections 6.1, 7)
----------------------------------------------------------------------

- Implement packet encode/decode for base RIFT packet header and content envelope.
- Implement LIE, TIE, TIDE, and TIRE message handling framework.
- Add parser/serializer unit tests with malformed-packet coverage.

Validation:

- Unit tests for round-trip encoding and decoding.
- Negative tests for invalid lengths, unknown mandatory fields, and replay counters.

Phase 3: Adjacency and LIE FSM (RFC 9692 Section 6.2)
-----------------------------------------------------

- Implement interface discovery, neighbor tracking, and ThreeWay adjacency establishment.
- Add hold timers, state transitions, and packet transmission pacing.

Validation:

- Topotest with two and three node links for Up/Down and flapping behavior.
- FSM transition assertions in unit tests.

Phase 4: TIE Database and Flooding (RFC 9692 Sections 6.3.x)
------------------------------------------------------------

- Implement TIE store, flooding scopes, initial sync (TIDE/TIRE), and purge/rollover behavior.
- Implement northbound and southbound flooding controls.

Validation:

- Multi-node topotests with database convergence and sequence-number monotonicity checks.

Phase 5: Reachability and Route Programming (RFC 9692 Section 6.4)
-------------------------------------------------------------------

- Implement northbound and southbound SPF computations.
- Program RIB/FIB via zebra and handle ECMP behavior.

Validation:

- Convergence tests for northbound and southbound routes.
- Route consistency checks between `riftd` and zebra.

Phase 6: Disaggregation and Fallen-Leaf Handling (RFC 9692 Section 6.5)
------------------------------------------------------------------------

- Implement positive and negative disaggregation.
- Add failure-triggered disaggregation and withdrawal behavior.

Validation:

- Topotests for single-plane and multi-plane failure scenarios.
- Traffic-forwarding assertions under failure and recovery.

Phase 7: ZTP and Advanced Functions (RFC 9692 Sections 6.7 and 6.8)
--------------------------------------------------------------------

- Implement optional ZTP level determination and automatic node bring-up.
- Implement prioritized optional features in RFC 9692 Section 6.8.

Validation:

- Deterministic topology formation tests from minimal initial configuration.

Phase 8: YANG/Northbound Data Model (RFC 9719)
----------------------------------------------

- Implement RFC 9719 YANG module and northbound callbacks.
- Expose configuration, state, and notifications through FRR northbound interfaces.

Validation:

- YANG schema validation.
- Northbound integration tests for config round-trip and state visibility.

