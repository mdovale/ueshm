#!/usr/bin/env bash
# Builds uectl and the tests, then runs every ctest test. The tests do not
# start Unreal, so no engine is needed. Runs on macOS, Linux, and Windows
# Git Bash. Written for bash 3.2, the version macOS ships.
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
BUILD_DIR="$ROOT/build"
CONFIG=Release
DO_BUILD=1
CTEST_ARGS=()

if [ -t 1 ] && [ -z "${NO_COLOR:-}" ]; then
	C_BOLD=$'\033[1m'; C_DIM=$'\033[2m'; C_RED=$'\033[31m'
	C_GREEN=$'\033[32m'; C_BLUE=$'\033[34m'; C_RESET=$'\033[0m'
else
	C_BOLD=; C_DIM=; C_RED=; C_GREEN=; C_BLUE=; C_RESET=
fi

usage() {
	cat <<EOF
usage: ./test.sh [--no-build] [--config <Release|Debug>] [-- <ctest args>]

Builds uectl and the tests with ./build.sh --tool-only, then runs
ctest --output-on-failure on build/. Arguments after -- go to ctest,
for example: ./test.sh -- -R ring

  --no-build      Run the tests already in build/.
  --config <cfg>  CMake configuration. Default: Release.
  -h, --help      Show this help.
EOF
}

die() { printf '%serror:%s %s\n' "$C_RED$C_BOLD" "$C_RESET" "$*" >&2; exit 1; }

fmt_secs() {
	if [ "$1" -ge 60 ]; then
		printf '%dm%02ds' $(($1 / 60)) $(($1 % 60))
	else
		printf '%ds' "$1"
	fi
}

while [ $# -gt 0 ]; do
	case "$1" in
	--no-build) DO_BUILD=0; shift ;;
	--config)
		[ $# -ge 2 ] || die "--config needs a value"
		CONFIG=$2; shift 2 ;;
	--config=*) CONFIG=${1#*=}; shift ;;
	-h|--help) usage; exit 0 ;;
	--) shift; CTEST_ARGS=("$@"); break ;;
	*) usage >&2; die "unknown option: $1" ;;
	esac
done

command -v ctest >/dev/null 2>&1 || die "ctest is not on PATH. Install CMake 3.20 or newer."

if [ "$DO_BUILD" = 1 ]; then
	"$ROOT/build.sh" --tool-only --config "$CONFIG"
	printf '\n'
elif [ ! -f "$BUILD_DIR/CTestTestfile.cmake" ]; then
	die "build/ has no tests. Run ./test.sh without --no-build."
fi

build_native=$BUILD_DIR
case "$(uname -s)" in
MINGW*|MSYS*|CYGWIN*) build_native=$(cygpath -w "$BUILD_DIR") ;;
esac

count=$(ctest --test-dir "$build_native" -C "$CONFIG" -N ${CTEST_ARGS[@]+"${CTEST_ARGS[@]}"} |
	sed -n 's/^Total Tests: *//p' | tr -d '\r' || true)
printf '%sRun %s unit tests%s %s(%s)%s\n' "$C_BOLD$C_BLUE" "${count:-the}" "$C_RESET" \
	"$C_DIM" "$CONFIG" "$C_RESET"

t0=$SECONDS
if ctest --test-dir "$build_native" --output-on-failure -C "$CONFIG" \
	${CTEST_ARGS[@]+"${CTEST_ARGS[@]}"}; then
	printf '\n%sAll tests passed%s in %s\n' "$C_GREEN$C_BOLD" "$C_RESET" "$(fmt_secs $((SECONDS - t0)))"
else
	status=$?
	printf '\n%sTests failed%s in %s. The output above names each failing test.\n' \
		"$C_RED$C_BOLD" "$C_RESET" "$(fmt_secs $((SECONDS - t0)))" >&2
	exit "$status"
fi
