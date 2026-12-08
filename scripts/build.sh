#!/usr/bin/env bash
# Build the simulators (run scripts/setup.sh once first).
#
#   scripts/build.sh                       what the paper's figures run (scripts/limo.py): ChampSim's
#                                          1- and 4-core configs in ChampSim/dpc4/, and Scarab opt
#   scripts/build.sh champsim [cfg.json..] ChampSim, one executable per config (default: those
#                                          four); each config's "executable_name" lands in
#                                          ChampSim/bin/
#   scripts/build.sh scarab [opt|dbg]      Scarab (default opt) -> scarab/src/build/<mode>/scarab
set -euo pipefail

. "$(dirname "${BASH_SOURCE[0]}")/env.sh"
JOBS="$(nproc)"

build_champsim() {
  local configs=() config
  for config in "$@"; do
    configs+=("$(realpath "${config}")")
  done
  [ ${#configs[@]} -eq 0 ] && configs=("${LIMO_ROOT}"/ChampSim/dpc4/{1C.400mtps,4C.1600mtps}.{no.no.lru,berti.pythia.mockingjay}.json)
  cd "${LIMO_ROOT}/ChampSim"
  if [ ! -d vcpkg_installed ]; then
    vcpkg/bootstrap-vcpkg.sh -disableMetrics
    vcpkg/vcpkg install
  fi
  # config.sh merges several files into one config; a JSON list builds one executable each
  local list
  list="$(mktemp --suffix=.json)"
  python3 - "${list}" "${configs[@]}" <<'EOF'
import json, sys
json.dump([json.load(open(path)) for path in sys.argv[2:]], open(sys.argv[1], "w"))
EOF
  ./config.sh "${list}"
  rm -f "${list}"
  make -j "${JOBS}"
}

build_scarab() {
  [ -d "${PIN_ROOT}" ] || { echo "No PIN kit at ${PIN_ROOT}: run scripts/setup.sh" >&2; exit 1; }
  # Scarab's Makefile runs an unbounded `make -j`; the load limit keeps it from
  # swamping a shared login node.
  MAKEFLAGS="-l ${JOBS}" make -C "${LIMO_ROOT}/scarab/src" "${1:-opt}"
}

case "${1:-all}" in
  champsim) shift; build_champsim "$@" ;;
  scarab) shift; build_scarab "$@" ;;
  all | artifact) build_champsim; build_scarab opt ;;
  *) echo "usage: $0 [all | champsim [config.json ...] | scarab [opt|dbg]]" >&2; exit 2 ;;
esac
