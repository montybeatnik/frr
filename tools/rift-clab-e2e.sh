#!/usr/bin/env bash
set -euo pipefail

LAB_NAME="${LAB_NAME:-rift-dev}"
TIMEOUT_SEC="${TIMEOUT_SEC:-60}"
POLL_SEC="${POLL_SEC:-2}"
RUN_FAILURE_TEST="${RUN_FAILURE_TEST:-1}"

SPINES=(r1 r3)
LEAVES=(r2 r4 r5 r6)
ALL_NODES=(r1 r2 r3 r4 r5 r6)

# Expected neighbors in this 2-spine/4-leaf lab.
declare -A EXPECT_NEIGHBORS=(
  [r1]=4
  [r2]=2
  [r3]=4
  [r4]=2
  [r5]=2
  [r6]=2
)

# Leaf local loopback prefixes.
declare -A LEAF_PREFIX=(
  [r2]="10.10.1.0/24"
  [r4]="10.10.2.0/24"
  [r5]="10.10.3.0/24"
  [r6]="10.10.4.0/24"
)

# Failure injection path r1<->r5.
FAIL_A_NODE="r1"
FAIL_A_IF="eth3"
FAIL_B_NODE="r5"
FAIL_B_IF="eth1"
FAIL_PREFIX="10.10.3.0/24"

pass() { printf "[PASS] %s\n" "$*"; }
info() { printf "[INFO] %s\n" "$*"; }
fail() { printf "[FAIL] %s\n" "$*" >&2; exit 1; }

cname() {
  printf "clab-%s-%s" "$LAB_NAME" "$1"
}

cexec() {
  local node="$1"
  shift
  docker exec "$(cname "$node")" "$@"
}

vty() {
  local node="$1"
  local cmd="$2"
  local out
  local rc

  # Some lab images don't ship /etc/frr/vtysh.conf and vtysh emits a noisy
  # warning plus "processing failure: 11" even when operational show commands
  # succeed. Filter those known non-fatal lines so tests key off real output.
  out="$(cexec "$node" vtysh -c "$cmd" 2>&1)" || rc=$?
  rc="${rc:-0}"
  out="$(printf '%s\n' "$out" | sed \
    -e "/^% Can't open configuration file \\/etc\\/frr\\/vtysh.conf due to 'No such file or directory'\\.$/d" \
    -e '/^Configuration file\[\/etc\/frr\/frr.conf\] processing failure: 11$/d')"

  if grep -Eq 'connecting to .*failed|is not running' <<<"$out"; then
    printf '%s\n' "$out" >&2
    return 1
  fi

  # If the command still failed and we don't have the known benign noise, fail.
  if [[ "$rc" -ne 0 && -n "$out" ]]; then
    printf '%s\n' "$out" >&2
    return "$rc"
  fi

  printf '%s\n' "$out"
}

wait_until() {
  local what="$1"
  local condition_cmd="$2"
  local start now
  start="$(date +%s)"
  while true; do
    if eval "$condition_cmd"; then
      pass "$what"
      return 0
    fi
    now="$(date +%s)"
    if (( now - start >= TIMEOUT_SEC )); then
      fail "timeout waiting for: $what"
    fi
    sleep "$POLL_SEC"
  done
}

require_cmd() {
  command -v "$1" >/dev/null 2>&1 || fail "missing required command: $1"
}

require_container() {
  local node="$1"
  docker inspect "$(cname "$node")" >/dev/null 2>&1 || \
    fail "container not found: $(cname "$node") (is containerlab deployed?)"
}

count_up_neighbors() {
  local node="$1"
  vty "$node" "show rift neighbors" | awk 'NR>1 && $3=="Up" {c++} END {print c+0}'
}

has_rift_route_installed() {
  local node="$1"
  local prefix="$2"
  vty "$node" "show ip route $prefix" 2>/dev/null | grep -qi 'Known via "rift"'
}

has_route_in_rift_table() {
  local node="$1"
  local prefix="$2"
  vty "$node" "show rift routes" | grep -q "$prefix"
}

route_dir_for_prefix() {
  local node="$1"
  local prefix="$2"
  vty "$node" "show rift routes" | awk -v pfx="$prefix" '
    $1 ~ pfx {print $4; exit}
  '
}

show_snapshot() {
  local node="$1"
  info "--- ${node} status ---"
  vty "$node" "show rift status" || true
  vty "$node" "show rift neighbors" || true
  vty "$node" "show rift routes" || true
}

main() {
  require_cmd docker

  for n in "${ALL_NODES[@]}"; do
    require_container "$n"
  done

  info "Phase 1: daemon and baseline health"
  for n in "${ALL_NODES[@]}"; do
    vty "$n" "show rift status" >/tmp/rift-status-"$n".txt || fail "$n: unable to query show rift status"
    grep -q 'udp-socket: up' /tmp/rift-status-"$n".txt || fail "$n: udp-socket down"
    grep -q 'zebra-client: up' /tmp/rift-status-"$n".txt || fail "$n: zebra-client down"
    pass "$n: status reachable (UDP/Zebra up)"
  done

  info "Phase 2: adjacency formation"
  for n in "${ALL_NODES[@]}"; do
    expected="${EXPECT_NEIGHBORS[$n]}"
    wait_until "$n has $expected RIFT neighbors Up" \
      "[[ \$(count_up_neighbors $n) -eq $expected ]]"
  done

  info "Phase 3: route/TIE sanity"
  for s in "${SPINES[@]}"; do
    vty "$s" "show rift tie-db" >/tmp/rift-tie-"$s".txt
    entries="$(awk '/entries:/ {print $2}' /tmp/rift-tie-"$s".txt | tail -n1)"
    [[ -n "$entries" && "$entries" -gt 0 ]] || fail "$s: tie-db appears empty"
    pass "$s: tie-db has entries ($entries)"
  done

  for l in "${LEAVES[@]}"; do
    pfx="${LEAF_PREFIX[$l]}"
    has_route_in_rift_table "$l" "$pfx" || fail "$l: missing self prefix $pfx in show rift routes"
    pass "$l: self prefix visible in RIFT route table ($pfx)"
  done

  for s in "${SPINES[@]}"; do
    for pfx in "${LEAF_PREFIX[r2]}" "${LEAF_PREFIX[r4]}" "${LEAF_PREFIX[r5]}" "${LEAF_PREFIX[r6]}"; do
      has_route_in_rift_table "$s" "$pfx" || fail "$s: missing learned leaf prefix in RIFT table ($pfx)"
      dir="$(route_dir_for_prefix "$s" "$pfx")"
      [[ "$dir" == "South" ]] || fail "$s: expected southbound route dir for $pfx, got '$dir'"
    done
    pass "$s: has all learned leaf specifics in RIFT table"
  done

  if [[ "$RUN_FAILURE_TEST" != "1" ]]; then
    info "RUN_FAILURE_TEST=$RUN_FAILURE_TEST, skipping failure injection phase"
    info "All selected checks passed"
    return 0
  fi

  info "Phase 4: failure injection (${FAIL_A_NODE}:${FAIL_A_IF} <-> ${FAIL_B_NODE}:${FAIL_B_IF})"
  cexec "$FAIL_A_NODE" ip link set "$FAIL_A_IF" down
  cexec "$FAIL_B_NODE" ip link set "$FAIL_B_IF" down

  wait_until "${FAIL_A_NODE} sees neighbor ${FAIL_PREFIX} origin link down effect" \
    "! has_route_in_rift_table $FAIL_A_NODE $FAIL_PREFIX"

  wait_until "${FAIL_A_NODE} loses installed RIFT route for $FAIL_PREFIX" \
    "! has_rift_route_installed $FAIL_A_NODE $FAIL_PREFIX"

  info "Phase 5: recovery"
  cexec "$FAIL_A_NODE" ip link set "$FAIL_A_IF" up
  cexec "$FAIL_B_NODE" ip link set "$FAIL_B_IF" up

  wait_until "${FAIL_A_NODE} relearns $FAIL_PREFIX after recovery" \
    "has_route_in_rift_table $FAIL_A_NODE $FAIL_PREFIX"

  wait_until "${FAIL_A_NODE} reinstalls RIFT route for $FAIL_PREFIX" \
    "has_rift_route_installed $FAIL_A_NODE $FAIL_PREFIX"

  info "All E2E checks passed"
}

trap 'echo "[INFO] collecting snapshots on failure"; for n in "${ALL_NODES[@]}"; do show_snapshot "$n"; done' ERR

main "$@"
