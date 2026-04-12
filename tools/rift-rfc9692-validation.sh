#!/usr/bin/env bash
set -euo pipefail

LAB_NAME="${LAB_NAME:-rift-dev}"
TIMEOUT_SEC="${TIMEOUT_SEC:-60}"
POLL_SEC="${POLL_SEC:-2}"
RUN_BASELINE="${RUN_BASELINE:-1}"
RUN_MUTATION_TESTS="${RUN_MUTATION_TESTS:-1}"

SPINES=(r1 r3)
LEAVES=(r2 r4 r5 r6)
ALL_NODES=(r1 r2 r3 r4 r5 r6)

declare -A EXPECT_NEIGHBORS=(
  [r1]=4
  [r2]=2
  [r3]=4
  [r4]=2
  [r5]=2
  [r6]=2
)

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

  out="$(cexec "$node" vtysh -c "$cmd" 2>&1)" || rc=$?
  rc="${rc:-0}"
  out="$(printf '%s\n' "$out" | sed \
    -e "/^% Can't open configuration file \/etc\/frr\/vtysh.conf due to 'No such file or directory'\.$/d" \
    -e '/^Configuration file\[\/etc\/frr\/frr.conf\] processing failure: 11$/d')"

  if grep -Eq 'connecting to .*failed|is not running' <<<"$out"; then
    printf '%s\n' "$out" >&2
    return 1
  fi

  if [[ "$rc" -ne 0 && -n "$out" ]]; then
    printf '%s\n' "$out" >&2
    return "$rc"
  fi

  printf '%s\n' "$out"
}

vty_cfg() {
  local node="$1"
  local cmd="$2"
  local out
  local rc

  out="$(cexec "$node" vtysh -c "conf t" -c "$cmd" -c "end" 2>&1)" || rc=$?
  rc="${rc:-0}"
  out="$(printf '%s\n' "$out" | sed \
    -e "/^% Can't open configuration file \/etc\/frr\/vtysh.conf due to 'No such file or directory'\.$/d" \
    -e '/^Configuration file\[\/etc\/frr\/frr.conf\] processing failure: 11$/d')"

  if [[ "$rc" -ne 0 ]]; then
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
    fail "container not found: $(cname "$node")"
}

count_up_neighbors() {
  local node="$1"
  vty "$node" "show rift neighbors" | awk 'NR>1 && $3=="Up" {c++} END {print c+0}'
}

sum_invalid_level_drops() {
  local node="$1"
  vty "$node" "show rift neighbors detail" | awk '/rx-invalid-level-drops:/ {s += $2} END {print s+0}'
}

has_dynamic_neighbor() {
  local node="$1"
  vty "$node" "show rift neighbors" | grep -q ' dynamic '
}

tie_db_has_named_nodes() {
  local node="$1"
  vty "$node" "show rift tie-db detail" | grep -Eq 'r[0-9]+_(leaf|spine)'
}

show_snapshot() {
  local node="$1"
  info "--- ${node} ---"
  vty "$node" "show rift status" || true
  vty "$node" "show rift neighbors detail" || true
  vty "$node" "show rift tie-db detail" || true
  vty "$node" "show rift routes" || true
}

run_baseline() {
  info "Phase A: baseline E2E"
  LAB_NAME="$LAB_NAME" TIMEOUT_SEC="$TIMEOUT_SEC" POLL_SEC="$POLL_SEC" \
    RUN_FAILURE_TEST=1 tools/rift-clab-e2e.sh
  pass "baseline e2e"
}

run_level_compat_test() {
  local before

  info "Phase B: level compatibility mutation"
  before="$(sum_invalid_level_drops r2)"
  vty_cfg r2 "rift local-level 3" >/dev/null

  wait_until "r2 adjacencies drop on incompatible levels" \
    "[[ \$(count_up_neighbors r2) -lt ${EXPECT_NEIGHBORS[r2]} ]]"

  wait_until "r2 invalid-level drops increment" \
    "[[ \$(sum_invalid_level_drops r2) -gt $before ]]"

  vty_cfg r2 "rift local-level 0" >/dev/null
  wait_until "r2 adjacencies recover" \
    "[[ \$(count_up_neighbors r2) -eq ${EXPECT_NEIGHBORS[r2]} ]]"
}

run_ztp_discovery_test() {
  info "Phase C: ZTP dynamic peer discovery"

  vty_cfg r1 "rift ztp" >/dev/null
  vty_cfg r1 "no rift peer 10.0.0.5" >/dev/null

  wait_until "r1 rediscovers peer dynamically" "has_dynamic_neighbor r1"

  # Cleanup to original state.
  vty_cfg r1 "rift peer 10.0.0.5" >/dev/null
  vty_cfg r1 "no rift ztp" >/dev/null
}

run_named_tiedb_check() {
  local n

  info "Phase D: node-name visibility in TIE DB"
  for n in "${ALL_NODES[@]}"; do
    tie_db_has_named_nodes "$n" || fail "$n: tie-db missing node-name labels"
    pass "$n: tie-db includes node-name labels"
  done
}

main() {
  local n

  require_cmd docker
  for n in "${ALL_NODES[@]}"; do
    require_container "$n"
  done

  if [[ "$RUN_BASELINE" == "1" ]]; then
    run_baseline
  else
    info "RUN_BASELINE=$RUN_BASELINE, skipping baseline e2e"
  fi

  if [[ "$RUN_MUTATION_TESTS" != "1" ]]; then
    info "RUN_MUTATION_TESTS=$RUN_MUTATION_TESTS, skipping mutation tests"
    info "RFC 9692 validation completed"
    return 0
  fi

  run_level_compat_test
  run_ztp_discovery_test
  run_named_tiedb_check

  info "RFC 9692 validation completed"
}

trap 'echo "[INFO] collecting snapshots on failure"; for n in "${ALL_NODES[@]}"; do show_snapshot "$n"; done' ERR

main "$@"
