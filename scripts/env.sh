# Environment for building and running the simulators. Source it: `. scripts/env.sh`.
# The build scripts and the slurm job wrappers source it themselves.

LIMO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
export LIMO_ROOT

# PIN kit from Intel SDE 9.44 (scripts/setup.sh), as in upstream's scarab-infra
export PIN_ROOT="${LIMO_ROOT}/tools/sde-external-9.44.0-2024-08-22-lin/pinkit"
# Scarab's DynamoRIO memtrace frontend
export SCARAB_ENABLE_PT_MEMTRACE=1
# Scarab's power model (--power_intf_on), from scripts/setup.sh
export MCPAT_BIN="${LIMO_ROOT}/tools/mcpat/mcpat"
export CACTI_BIN="${LIMO_ROOT}/tools/cacti/cacti"

# A compiler toolchain prefix: the conda-forge environment scripts/setup.sh creates by
# default (the paper's exact packages: gcc/gxx 11, cmake 3, zlib, zstd-static, boost
# headers, Python with pandas), or an existing one linked there. Without it, the system's
# tools are used (LIMO_TOOLCHAIN=system). It is put on PATH without activating it (activation would add
# its own CFLAGS/CXXFLAGS). Its gcc's specs add -rpath <prefix>/lib to every link, so the
# binaries load its libstdc++, libgcc_s and zlib at run time: it must stay in place (and
# unchanged) while jobs run.
if [ -d "${LIMO_ROOT}/tools/toolchain/bin" ]; then
  _limo_tc="$(cd "${LIMO_ROOT}/tools/toolchain" && pwd -P)"
  export PATH="${_limo_tc}/bin:${PATH}"
  export CC="${_limo_tc}/bin/gcc" CXX="${_limo_tc}/bin/g++"
  export CPATH="${_limo_tc}/include${CPATH:+:${CPATH}}"
  export LIBRARY_PATH="${_limo_tc}/lib${LIBRARY_PATH:+:${LIBRARY_PATH}}"
  export CMAKE_PREFIX_PATH="${_limo_tc}${CMAKE_PREFIX_PATH:+:${CMAKE_PREFIX_PATH}}"
  # The toolchain's linker looks for the libraries a shared library needs (DynamoRIO's
  # libdrsyms.so needs libz.so.1) only in its sysroot; -rpath-link only adds a link-time
  # search directory and records nothing in the binaries
  export LDFLAGS="-Wl,-rpath-link,${_limo_tc}/lib${LDFLAGS:+ ${LDFLAGS}}"
  unset _limo_tc
fi

# Libraries scripts/setup.sh built because the system lacks them (static, so the
# binaries need nothing at run time)
if [ -d "${LIMO_ROOT}/tools/deps" ]; then
  export CPATH="${LIMO_ROOT}/tools/deps/include${CPATH:+:${CPATH}}"
  export LIBRARY_PATH="${LIMO_ROOT}/tools/deps/lib${LIBRARY_PATH:+:${LIBRARY_PATH}}"
  export CMAKE_PREFIX_PATH="${LIMO_ROOT}/tools/deps${CMAKE_PREFIX_PATH:+:${CMAKE_PREFIX_PATH}}"
fi
