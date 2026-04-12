# RIFT RFC 9692 Validation Plan (Containerlab)

This plan is tailored to the current FRR `riftd` implementation in this repo and the `clab-rift.yml` lab topology (2 spines, 4 leaves).

## Scope

The tests focus on RFC 9692 behavior categories that are implemented in this phase:
- LIE adjacency bring-up and level compatibility
- Directional flooding expectations (northbound/southbound)
- Prefix/TIE origination and withdrawal
- Southbound disaggregation/suppression policy transitions
- Topology-change convergence (link down/up)
- ZTP scaffolding (dynamic peer discovery from LIE hello)

The tests do **not** claim full RFC 9692 compliance (for example, full TIDE/TIRE sync and full ZTP offer/election behavior are still incremental work items).

## Lab Assumptions

- Lab deployed from `clab-rift.yml`
- Nodes: `r1 r2 r3 r4 r5 r6`
- Spines: `r1 r3`
- Leaves: `r2 r4 r5 r6`

## Fast Path (Automated)

Run baseline E2E checks:

```bash
tools/rift-clab-e2e.sh
```

Run RFC-oriented validator (includes baseline + mutation checks):

```bash
tools/rift-rfc9692-validation.sh
```

## Detailed Command Checklist (Manual)

### 1) Baseline health

On each node:

```bash
vtysh -c "show rift status"
vtysh -c "show rift neighbors"
vtysh -c "show rift neighbors detail"
vtysh -c "show rift tie-db detail"
vtysh -c "show rift routes"
vtysh -c "show ip route"
```

Expected:
- `udp-socket: up`
- `zebra-client: up`
- neighbors reach `ThreeWay`
- tie-db has node and prefix TIEs

### 2) LIE level compatibility

On leaf `r2`:

```bash
vtysh -c "conf t" -c "rift local-level 3" -c "end"
```

Check:

```bash
vtysh -c "show rift neighbors detail"
```

Expected:
- adjacencies drop (incompatible level gap)
- `rx-invalid-level-drops` increases

Restore:

```bash
vtysh -c "conf t" -c "rift local-level 0" -c "end"
```

Expected: neighbors recover to `Up`.

### 3) Directional route-plane behavior

On spines (`r1`, `r3`):

```bash
vtysh -c "show rift routes"
```

Expected:
- leaf prefixes present
- `Dir` column shows `South` for leaf-origin specifics

### 4) Prefix/TIE change propagation

On `r5`:

```bash
vtysh -c "conf t" -c "rift prefix 10.10.30.0/24" -c "end"
```

On `r1`:

```bash
vtysh -c "show rift tie-db detail" | grep 10.10.30.0/24
```

Withdraw:

```bash
vtysh -c "conf t" -c "no rift prefix 10.10.30.0/24" -c "end"
```

Expected:
- TIE and route appear after add
- route is removed after withdraw

### 5) Topology change convergence

Example link flap (`r1:eth3` <-> `r5:eth1`):

```bash
docker exec clab-rift-dev-r1 ip link set eth3 down
docker exec clab-rift-dev-r5 ip link set eth1 down
```

Check route withdrawal on `r1`:

```bash
vtysh -c "show rift routes" | grep 10.10.3.0/24
vtysh -c "show ip route 10.10.3.0/24"
```

Recover:

```bash
docker exec clab-rift-dev-r1 ip link set eth3 up
docker exec clab-rift-dev-r5 ip link set eth1 up
```

Expected:
- affected route withdraws then reinstalls
- adjacency and counters recover

### 6) ZTP scaffolding

On `r1`:

```bash
vtysh -c "conf t" -c "rift ztp" -c "no rift peer 10.0.0.5" -c "end"
```

Check:

```bash
vtysh -c "show rift neighbors" | grep 10.0.0.5
vtysh -c "show rift status"
```

Expected:
- peer rediscovered with source `dynamic`
- dynamic peer count increments

Cleanup:

```bash
vtysh -c "conf t" -c "rift peer 10.0.0.5" -c "no rift ztp" -c "end"
```

### 7) Node-name visibility

```bash
vtysh -c "show rift neighbors"
vtysh -c "show rift tie-db detail"
```

Expected:
- node labels like `r5_leaf`, `r1_spine` present

## Pass Criteria

A run is considered on-track when:
- all baseline checks pass
- level mismatch test causes expected adjacency rejection and recovers cleanly
- route directionality and route install behavior match expected plane semantics
- link flap converges with withdrawal + recovery
- ZTP dynamic peer discovery works in scaffold mode
- TIE DB and neighbors include node-name labels

## Troubleshooting Notes

- In some container images, `vtysh` prints warnings about missing `/etc/frr/vtysh.conf` and config processing status; treat known warning lines as non-fatal if daemon queries succeed.
- If a check fails, collect on each node:
  - `show rift status`
  - `show rift neighbors detail`
  - `show rift tie-db detail`
  - `show rift routes`
  - `show ip route`
