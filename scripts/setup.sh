#!/usr/bin/env bash
# One-time setup of the tools the builds need, under tools/ (not committed):
#  - the PIN kit of Intel SDE 9.44, which Scarab's build requires;
#  - snappy and libconfig++, built from source as static libraries, only if the
#    system has no headers for them (e.g. on a cluster without root);
#  - McPAT and CACTI for Scarab's power model.
# Safe to rerun: finished steps are skipped.
set -euo pipefail

. "$(dirname "${BASH_SOURCE[0]}")/env.sh"
TOOLS="${LIMO_ROOT}/tools"
DEPS="${TOOLS}/deps"
JOBS="$(nproc)"
mkdir -p "${TOOLS}"

SDE=sde-external-9.44.0-2024-08-22-lin
SDE_SHA256=c6bc16fc6d1855049ea22daf214a8c00331713bc6a7b0c4d6955d6ed84148b9b
SNAPPY_VERSION=1.1.10
LIBCONFIG_VERSION=1.7.3
MCPAT_COMMIT=74d4759f3ba2dff8f5a69e07a68efdb46b42fb8c  # v1.3.0, the latest release
CACTI_COMMIT=1ffd8dfb10303d306ecd8d215320aea07651e878  # CACTI 7, the latest commit

# A conda-forge toolchain in tools/toolchain, which env.sh puts on PATH: GCC 11 (Scarab
# builds with -Werror), CMake below 4 (which rejects the old cmake_minimum_required of some
# dependencies, e.g. snappy's), Python 3.12 with pandas, scipy and matplotlib. Its packages
# are exactly those the paper's results were built with (toolchain-linux-64.txt), so it is
# the default: systems differ (e.g. Ubuntu 26.04 has GCC 15, CMake 4 and no pandas, and some
# clusters have no compiler at all). LIMO_TOOLCHAIN=system uses the system's tools
# instead; LIMO_TOOLCHAIN_SPEC=latest takes the newest matching packages instead of the
# exact ones. Without conda, a micromamba is downloaded into tools/.
if [ ! -d "${TOOLS}/toolchain" ] && [ "${LIMO_TOOLCHAIN:-conda}" != system ]; then
  echo "== conda-forge toolchain -> ${TOOLS}/toolchain"
  if command -v conda > /dev/null; then
    CONDA=(conda)
  else
    if [ ! -x "${TOOLS}/micromamba/bin/micromamba" ]; then
      echo "== micromamba -> ${TOOLS}/micromamba (no conda on PATH)"
      mkdir -p "${TOOLS}/micromamba/bin"
      # the static binary itself (the micro.mamba.pm tarball needs bzip2, which some machines lack)
      curl -fsSL -o "${TOOLS}/micromamba/bin/micromamba" \
        https://github.com/mamba-org/micromamba-releases/releases/latest/download/micromamba-linux-64
      chmod +x "${TOOLS}/micromamba/bin/micromamba"
    fi
    export MAMBA_ROOT_PREFIX="${TOOLS}/micromamba"
    CONDA=("${TOOLS}/micromamba/bin/micromamba")
  fi
  if [ "${LIMO_TOOLCHAIN_SPEC:-exact}" = latest ]; then
    "${CONDA[@]}" create -y -p "${TOOLS}/toolchain" --override-channels -c conda-forge \
      gcc=11 gxx=11 binutils "sysroot_linux-64=2.28" "cmake>=3.22,<3.32" make ninja zip unzip pkg-config \
      zlib zstd zstd-static libboost-headers "python=3.12" pandas scipy matplotlib-base
  else
    "${CONDA[@]}" create -y -p "${TOOLS}/toolchain" --file "${LIMO_ROOT}/scripts/toolchain-linux-64.txt"
  fi
  . "$(dirname "${BASH_SOURCE[0]}")/env.sh"
fi

if [ ! -d "${TOOLS}/${SDE}" ]; then
  echo "== Intel SDE ${SDE}"
  curl -fsSL -o "${TOOLS}/sde.tar.xz" "https://github.com/litz-lab/scarab-infra/releases/download/sde-9.44.0/${SDE}.tar.xz"
  echo "${SDE_SHA256}  ${TOOLS}/sde.tar.xz" | sha256sum -c -
  tar -xJf "${TOOLS}/sde.tar.xz" -C "${TOOLS}"
  rm "${TOOLS}/sde.tar.xz"
fi

# Whether the compiler finds a header (CPATH includes tools/deps once it exists)
has_header() { echo "#include <$1>" | g++ -E -x c++ - > /dev/null 2>&1; }

if ! has_header snappy.h; then
  echo "== snappy ${SNAPPY_VERSION} -> ${DEPS}"
  src="${TOOLS}/src/snappy-${SNAPPY_VERSION}"
  rm -rf "${src}" && mkdir -p "${src}"
  curl -fsSL "https://github.com/google/snappy/archive/refs/tags/${SNAPPY_VERSION}.tar.gz" | tar -xz -C "${src}" --strip-components=1
  cmake -S "${src}" -B "${src}/build" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="${DEPS}" \
    -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_SHARED_LIBS=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DSNAPPY_BUILD_TESTS=OFF -DSNAPPY_BUILD_BENCHMARKS=OFF > /dev/null
  cmake --build "${src}/build" -j "${JOBS}" > /dev/null
  cmake --install "${src}/build" > /dev/null
fi

if ! has_header libconfig.h++; then
  echo "== libconfig ${LIBCONFIG_VERSION} -> ${DEPS}"
  src="${TOOLS}/src/libconfig-${LIBCONFIG_VERSION}"
  rm -rf "${src}" && mkdir -p "${src}"
  curl -fsSL "https://github.com/hyperrealm/libconfig/releases/download/v${LIBCONFIG_VERSION}/libconfig-${LIBCONFIG_VERSION}.tar.gz" |
    tar -xz -C "${src}" --strip-components=1
  (cd "${src}" && ./configure --prefix="${DEPS}" --disable-shared --enable-static --with-pic --disable-examples > /dev/null &&
    make -j "${JOBS}" > /dev/null && make install > /dev/null)
fi

# McPAT and CACTI for Scarab's power model (--power_intf_on): the latest upstream
# versions, patched for Scarab (scripts/patches/). Delete tools/<name> to rebuild.
build_power_tool() {  # name, repository, commit, patch
  local dir="${TOOLS}/$1"
  [ -x "${dir}/$1" ] && return
  echo "== $1 $3"
  rm -rf "${dir}"
  git clone -q "$2" "${dir}"
  git -C "${dir}" checkout -q "$3"
  git -C "${dir}" apply "${LIMO_ROOT}/scripts/patches/$4"
  make -C "${dir}" -j "${JOBS}" opt > "${dir}/build.log" 2>&1 || { cat "${dir}/build.log"; exit 1; }
}
build_power_tool mcpat https://github.com/HewlettPackard/mcpat.git "${MCPAT_COMMIT}" mcpat-1.3.0.patch
build_power_tool cacti https://github.com/HewlettPackard/cacti.git "${CACTI_COMMIT}" cacti-7-1ffd8df.patch

# ChampSim's libraries (vcpkg.json), here because they download: compute nodes may have no internet
if [ ! -d "${LIMO_ROOT}/ChampSim/vcpkg_installed" ]; then
  echo "== ChampSim's libraries (vcpkg)"
  (cd "${LIMO_ROOT}/ChampSim" && vcpkg/bootstrap-vcpkg.sh -disableMetrics > "${TOOLS}/vcpkg.log" 2>&1 &&
    vcpkg/vcpkg install >> "${TOOLS}/vcpkg.log" 2>&1) || { tail -30 "${TOOLS}/vcpkg.log"; exit 1; }
fi

echo "Tools ready in ${TOOLS}"
