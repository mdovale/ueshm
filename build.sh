#!/usr/bin/env bash
# Builds uectl and the tests with CMake, then the UEShmBridge plugin with
# Unreal's own build script. Runs on macOS, Linux, and Windows Git Bash.
# Written for bash 3.2, the version macOS ships.
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
BUILD_DIR="$ROOT/build"
UPROJECT="$ROOT/project/ueshm.uproject"
CONFIG=Release
ENGINE_ARG=${UE_ROOT:-}
ENGINE_ARG_SOURCE=UE_ROOT
DO_TOOL=1
DO_PLUGIN=1
CLEAN=0
NL=$'\n'

if [ -t 1 ] && [ -z "${NO_COLOR:-}" ]; then
	C_BOLD=$'\033[1m'; C_DIM=$'\033[2m'; C_RED=$'\033[31m'
	C_GREEN=$'\033[32m'; C_YELLOW=$'\033[33m'; C_BLUE=$'\033[34m'
	C_RESET=$'\033[0m'
else
	C_BOLD=; C_DIM=; C_RED=; C_GREEN=; C_YELLOW=; C_BLUE=; C_RESET=
fi

usage() {
	cat <<EOF
usage: ./build.sh [--engine <root>] [--tool-only | --plugin-only]
                  [--config <Release|Debug>] [--clean]

Builds uectl and the tests with CMake into build/, then the UEShmBridge
plugin with Unreal's Build.sh or Build.bat (UnrealEditor, Development).

  --engine <root>  Engine root, the folder that contains Engine/.
                   Default: \$UE_ROOT, then automatic discovery.
  --tool-only      Build uectl and the tests only. No engine needed.
  --plugin-only    Build the plugin only.
  --config <cfg>   CMake configuration for the tool. Default: Release.
  --clean          Delete that part's build output before building it.
                   The tool's is build/. The plugin's is project/Binaries,
                   project/Intermediate, project/DerivedDataCache,
                   project/Saved/UnrealBuildTool, and Binaries and
                   Intermediate under plugin/UEShmBridge.
  -h, --help       Show this help.
EOF
}

info() { printf '    %s\n' "$*"; }
warn() { printf '%s    warning:%s %s\n' "$C_YELLOW" "$C_RESET" "$*" >&2; }
die() { printf '%serror:%s %s\n' "$C_RED$C_BOLD" "$C_RESET" "$*" >&2; exit 1; }

fmt_secs() {
	if [ "$1" -ge 60 ]; then
		printf '%dm%02ds' $(($1 / 60)) $(($1 % 60))
	else
		printf '%ds' "$1"
	fi
}

STEP_N=0
STEP_TOTAL=0
STEP_T0=0
STEP_NAME=

step() {
	STEP_N=$((STEP_N + 1))
	STEP_NAME=$1
	STEP_T0=$SECONDS
	printf '\n%s[%d/%d] %s%s\n' "$C_BOLD$C_BLUE" "$STEP_N" "$STEP_TOTAL" "$1" "$C_RESET"
}

step_ok() {
	printf '%s    ok%s %s %s(%s)%s\n' "$C_GREEN$C_BOLD" "$C_RESET" "$STEP_NAME" \
		"$C_DIM" "$(fmt_secs $((SECONDS - STEP_T0)))" "$C_RESET"
}

step_fail() {
	printf '%s    FAILED%s %s %s(%s)%s\n' "$C_RED$C_BOLD" "$C_RESET" "$STEP_NAME" \
		"$C_DIM" "$(fmt_secs $((SECONDS - STEP_T0)))" "$C_RESET" >&2
	local line
	for line in "$@"; do
		printf '    %s\n' "$line" >&2
	done
	exit 1
}

run() {
	printf '%s    $' "$C_DIM"
	printf ' %q' "$@"
	printf '%s\n' "$C_RESET"
	"$@"
}

need() {
	command -v "$1" >/dev/null 2>&1 || die "$1 is not on PATH. $2"
}

while [ $# -gt 0 ]; do
	case "$1" in
	--engine)
		[ $# -ge 2 ] || die "--engine needs a path"
		ENGINE_ARG=$2; ENGINE_ARG_SOURCE=--engine; shift 2 ;;
	--engine=*)
		ENGINE_ARG=${1#*=}; ENGINE_ARG_SOURCE=--engine; shift ;;
	--config)
		[ $# -ge 2 ] || die "--config needs a value"
		CONFIG=$2; shift 2 ;;
	--config=*)
		CONFIG=${1#*=}; shift ;;
	--tool-only) DO_PLUGIN=0; shift ;;
	--plugin-only) DO_TOOL=0; shift ;;
	--clean) CLEAN=1; shift ;;
	-h|--help) usage; exit 0 ;;
	*) usage >&2; die "unknown option: $1" ;;
	esac
done

[ "$DO_TOOL" = 1 ] || [ "$DO_PLUGIN" = 1 ] || die "--tool-only and --plugin-only exclude each other"

case "$(uname -s)" in
Darwin) PLATFORM=Mac; BUILD_SCRIPT_REL=Engine/Build/BatchFiles/Mac/Build.sh ;;
Linux) PLATFORM=Linux; BUILD_SCRIPT_REL=Engine/Build/BatchFiles/Linux/Build.sh ;;
MINGW*|MSYS*|CYGWIN*) PLATFORM=Win64; BUILD_SCRIPT_REL=Engine/Build/BatchFiles/Build.bat ;;
*) die "unsupported host: $(uname -s)" ;;
esac

if [ "$PLATFORM" = Win64 ]; then
	need cygpath "Run this script from Git Bash."
fi

unix_path() {
	if [ "$PLATFORM" = Win64 ]; then cygpath -u "$1"; else printf '%s\n' "$1"; fi
}

native_path() {
	if [ "$PLATFORM" = Win64 ]; then cygpath -w "$1"; else printf '%s\n' "$1"; fi
}

rel() {
	case "$1" in
	"$ROOT"/*) printf '%s\n' "${1#"$ROOT"/}" ;;
	*) printf '%s\n' "$1" ;;
	esac
}

jobs_count() {
	if [ -n "${NUMBER_OF_PROCESSORS:-}" ]; then
		printf '%s\n' "$NUMBER_OF_PROCESSORS"
	else
		getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 2
	fi
}

# ---------------------------------------------------------------- tool

# The Visual Studio generator defaults to Win32, and shm_win.cpp is 64-bit.
# Other generators reject -A, so it is passed only to Visual Studio.
uses_vs_generator() {
	local cache="$BUILD_DIR/CMakeCache.txt" gen
	if [ -f "$cache" ]; then
		gen=$(sed -n 's/^CMAKE_GENERATOR:INTERNAL=//p' "$cache" | tr -d '\r')
	else
		gen=${CMAKE_GENERATOR:-Visual Studio}
	fi
	case "$gen" in
	"Visual Studio"*) return 0 ;;
	esac
	return 1
}

# Removes one existing tree. A missing path is not an error.
remove_tree() {
	[ -e "$1" ] || return 0
	info "removing $(rel "$1")/"
	rm -rf "$1" || step_fail "could not remove $(rel "$1")/. Close Unreal if it has the plugin loaded."
}

# Deletes the output of each part this run builds. The plugin trees are what
# Unreal's build writes for UEShmBridge; editor logs under project/Saved stay.
clean_outputs() {
	step "Clean"
	local removed=0 path
	if [ "$DO_TOOL" = 1 ] && [ -e "$BUILD_DIR" ]; then
		remove_tree "$BUILD_DIR"
		removed=1
	fi
	if [ "$DO_PLUGIN" = 1 ]; then
		for path in \
			"$ROOT/project/Binaries" \
			"$ROOT/project/Intermediate" \
			"$ROOT/project/DerivedDataCache" \
			"$ROOT/project/Saved/UnrealBuildTool" \
			"$ROOT/plugin/UEShmBridge/Binaries" \
			"$ROOT/plugin/UEShmBridge/Intermediate"
		do
			if [ -e "$path" ]; then
				remove_tree "$path"
				removed=1
			fi
		done
	fi
	[ "$removed" = 1 ] || info "nothing to remove"
	step_ok
}

configure_tool() {
	step "Configure CMake ($CONFIG)"
	local args
	args=(-S "$(native_path "$ROOT")" -B "$(native_path "$BUILD_DIR")" "-DCMAKE_BUILD_TYPE=$CONFIG")
	if [ "$PLATFORM" = Win64 ] && uses_vs_generator; then
		args+=(-A x64)
	fi
	if ! run cmake "${args[@]}"; then
		step_fail "CMake could not configure $(rel "$BUILD_DIR")/." \
			"A cache from another generator or platform needs --clean."
	fi
	step_ok
}

compile_tool() {
	step "Build uectl and the tests"
	if ! run cmake --build "$(native_path "$BUILD_DIR")" --config "$CONFIG" --parallel "$(jobs_count)"; then
		step_fail "The compiler output above names the failing file."
	fi
	local c
	UECTL=
	for c in "$BUILD_DIR/uectl" "$BUILD_DIR/$CONFIG/uectl.exe" "$BUILD_DIR/uectl.exe"; do
		if [ -f "$c" ]; then
			UECTL=$c
			break
		fi
	done
	[ -n "$UECTL" ] && info "uectl: $(rel "$UECTL")"
	step_ok
}

# ---------------------------------------------------------------- engine

first_match() {
	sed -n "s/$1/\\1/p" "$2" 2>/dev/null | tr -d '\r' | head -n 1 || true
}

is_version() {
	case "$1" in
	[0-9]*.[0-9]*) return 0 ;;
	esac
	return 1
}

engine_version() {
	local f="$1/Engine/Build/Build.version" major minor
	[ -f "$f" ] || return 0
	major=$(first_match '.*"MajorVersion"[^0-9]*\([0-9][0-9]*\).*' "$f")
	minor=$(first_match '.*"MinorVersion"[^0-9]*\([0-9][0-9]*\).*' "$f")
	if [ -n "$major" ] && [ -n "$minor" ]; then
		printf '%s.%s\n' "$major" "$minor"
	fi
}

normalize_engine() {
	local p
	p=$(unix_path "$1")
	p=${p%/}
	if [ "${p##*/}" = Engine ] && [ -d "$p/Build" ]; then
		p=${p%/Engine}
	fi
	printf '%s\n' "$p"
}

launcher_locations() {
	[ -f "$1" ] || return 0
	local p
	tr -d '\r' <"$1" |
		sed -n 's/.*"InstallLocation"[[:space:]]*:[[:space:]]*"\(.*\)".*/\1/p' |
		sed 's/\\\\/\\/g' |
		while IFS= read -r p; do
			printf 'Epic launcher\t%s\n' "$p"
		done
}

ini_locations() {
	[ -f "$1" ] || return 0
	local p
	tr -d '\r' <"$1" | sed -n '/=/s/^[^=]*=//p' |
		while IFS= read -r p; do
			printf 'Install.ini\t%s\n' "$p"
		done
}

reg_locations() {
	command -v reg >/dev/null 2>&1 || return 0
	local out p
	if [ -n "${2:-}" ]; then
		out=$(MSYS_NO_PATHCONV=1 reg query "$1" /v "$2" 2>/dev/null || true)
	else
		out=$(MSYS_NO_PATHCONV=1 reg query "$1" 2>/dev/null || true)
	fi
	printf '%s\n' "$out" | tr -d '\r' | sed -n 's/.*REG_SZ[[:space:]]*//p' |
		while IFS= read -r p; do
			printf 'registry\t%s\n' "$p"
		done
}

# Prints "<source><TAB><path>" for every place an engine may be installed,
# most specific first.
engine_candidates() {
	local want=$1 d
	case "$PLATFORM" in
	Mac)
		launcher_locations "$HOME/Library/Application Support/Epic/UnrealEngineLauncher/LauncherInstalled.dat"
		ini_locations "$HOME/Library/Application Support/Epic/UnrealEngine/Install.ini"
		if is_version "$want"; then
			for d in "/Users/Shared/Epic Games" "/Applications/Epic Games" "$HOME/Epic Games"; do
				printf 'default\t%s\n' "$d/UE_$want"
			done
		fi
		;;
	Linux)
		ini_locations "${XDG_CONFIG_HOME:-$HOME/.config}/Epic/UnrealEngine/Install.ini"
		if is_version "$want"; then
			for d in "$HOME/UE_$want" "$HOME/Epic Games/UE_$want" "/opt/UE_$want" \
				"/opt/unreal-engine/UE_$want"; do
				printf 'default\t%s\n' "$d"
			done
		fi
		for d in "$HOME/UnrealEngine" "/opt/UnrealEngine" "/opt/unreal-engine"; do
			printf 'default\t%s\n' "$d"
		done
		;;
	Win64)
		launcher_locations "$(unix_path "${PROGRAMDATA:-C:\\ProgramData}")/Epic/UnrealEngineLauncher/LauncherInstalled.dat"
		if is_version "$want"; then
			reg_locations "HKLM\\SOFTWARE\\EpicGames\\Unreal Engine\\$want" InstalledDirectory
		fi
		reg_locations "HKCU\\SOFTWARE\\Epic Games\\Unreal Engine\\Builds"
		if is_version "$want"; then
			for d in c d e f; do
				printf 'default\t%s\n' "/$d/Program Files/Epic Games/UE_$want" "/$d/Epic Games/UE_$want"
			done
		fi
		;;
	esac
}

# Sets ENGINE, ENGINE_SOURCE, and ENGINE_VERSION from the first candidate that
# has this host's build script and, when the project names a version, matches it.
discover_engine() {
	local want=$1 seen=$NL src path ver
	REJECTED=
	while IFS=$'\t' read -r src path; do
		[ -n "$path" ] || continue
		path=$(normalize_engine "$path")
		case "$seen" in
		*"$NL$path$NL"*) continue ;;
		esac
		seen="$seen$path$NL"
		[ -d "$path" ] || continue
		if [ ! -f "$path/$BUILD_SCRIPT_REL" ]; then
			REJECTED="$REJECTED$path ($src): no $BUILD_SCRIPT_REL$NL"
			continue
		fi
		ver=$(engine_version "$path")
		if is_version "$want" && [ "$ver" != "$want" ]; then
			REJECTED="$REJECTED$path ($src): version ${ver:-unknown}, project wants $want$NL"
			continue
		fi
		ENGINE=$path
		ENGINE_SOURCE=$src
		ENGINE_VERSION=$ver
		return 0
	done < <(engine_candidates "$want")
	return 1
}

locate_engine() {
	step "Locate Unreal Engine"
	[ -f "$UPROJECT" ] || step_fail "missing $(rel "$UPROJECT")"
	local want
	want=$(first_match '.*"EngineAssociation"[[:space:]]*:[[:space:]]*"\([^"]*\)".*' "$UPROJECT")
	info "project: $(rel "$UPROJECT") (EngineAssociation ${want:-none})"

	if [ -n "$ENGINE_ARG" ]; then
		ENGINE=$(normalize_engine "$ENGINE_ARG")
		ENGINE_SOURCE=$ENGINE_ARG_SOURCE
		[ -f "$ENGINE/$BUILD_SCRIPT_REL" ] ||
			step_fail "$ENGINE ($ENGINE_SOURCE) has no $BUILD_SCRIPT_REL." \
				"Pass the folder that contains Engine/."
		ENGINE_VERSION=$(engine_version "$ENGINE")
		if is_version "$want" && [ "$ENGINE_VERSION" != "$want" ]; then
			warn "engine is ${ENGINE_VERSION:-unknown}, project wants $want"
		fi
	elif ! discover_engine "$want"; then
		local line msgs
		msgs=("No Unreal Engine ${want:-} install was found for $PLATFORM.")
		if [ -n "$REJECTED" ]; then
			msgs+=("Rejected:")
			while IFS= read -r line; do
				[ -n "$line" ] && msgs+=("  $line")
			done <<<"$REJECTED"
		fi
		msgs+=("Pass --engine <root> or set UE_ROOT, or use --tool-only.")
		step_fail "${msgs[@]}"
	fi
	info "engine:  $ENGINE"
	info "version: ${ENGINE_VERSION:-unknown} (from $ENGINE_SOURCE)"
	step_ok
}

# ---------------------------------------------------------------- plugin

PLUGIN_BIN_DIRS=("$ROOT/project/Binaries/$PLATFORM" "$ROOT/plugin/UEShmBridge/Binaries/$PLATFORM")

# A macOS relink can write a new libUnrealEditor-UEShmBridge-NNNN.dylib and
# leave UnrealEditor.modules naming an older one. The editor then loads the
# old plugin. Prints the stale manifest's directory, or nothing.
stale_mac_manifest() {
	local dir named newest
	for dir in "${PLUGIN_BIN_DIRS[@]}"; do
		[ -f "$dir/UnrealEditor.modules" ] || continue
		named=$(first_match '.*"UEShmBridge"[[:space:]]*:[[:space:]]*"\([^"]*\)".*' "$dir/UnrealEditor.modules")
		newest=$(ls -t "$dir"/libUnrealEditor-UEShmBridge*.dylib 2>/dev/null | head -n 1 || true)
		if [ -n "$named" ] && [ -n "$newest" ] && [ "$named" != "${newest##*/}" ]; then
			printf '%s\n' "$dir"
			return 0
		fi
	done
	return 0
}

run_ubt() {
	local script="$ENGINE/$BUILD_SCRIPT_REL"
	local project_arg="-Project=$(native_path "$UPROJECT")"
	if [ "$PLATFORM" = Win64 ]; then
		export MSYS_NO_PATHCONV=1
		run "$script" UnrealEditor Win64 Development "$project_arg" -WaitMutex
	else
		run "$script" UnrealEditor "$PLATFORM" Development "$project_arg" -WaitMutex
	fi
}

compile_plugin() {
	step "Build UEShmBridge (UnrealEditor $PLATFORM Development)"
	local log="$BUILD_DIR/logs/plugin-$PLATFORM.log" stale out
	mkdir -p "${log%/*}"
	info "log: $(rel "$log")"
	if ! run_ubt 2>&1 | tee "$log"; then
		step_fail "Unreal's build failed. The full output is in $(rel "$log")." \
			"Close a running editor on this project, then rerun."
	fi
	if [ "$PLATFORM" = Mac ]; then
		stale=$(stale_mac_manifest)
		if [ -n "$stale" ]; then
			warn "$(rel "$stale")/UnrealEditor.modules names an older dylib; rebuilding"
			rm -f "$stale/UnrealEditor.modules" "$stale/UnrealEditor.target"
			if ! run_ubt 2>&1 | tee -a "$log"; then
				step_fail "The rebuild after the manifest reset failed. See $(rel "$log")."
			fi
			stale=$(stale_mac_manifest)
			[ -z "$stale" ] || step_fail "$(rel "$stale")/UnrealEditor.modules still names an older dylib."
		fi
	fi
	out=$(ls -t "${PLUGIN_BIN_DIRS[0]}"/*UEShmBridge* "${PLUGIN_BIN_DIRS[1]}"/*UEShmBridge* 2>/dev/null |
		grep -E '\.(dylib|so|dll)$' | head -n 1 || true)
	[ -n "$out" ] && info "plugin: $(rel "$out")"
	step_ok
}

# ---------------------------------------------------------------- main

if [ "$CLEAN" = 1 ]; then
	STEP_TOTAL=$((STEP_TOTAL + 1))
fi
if [ "$DO_TOOL" = 1 ]; then
	need cmake "Install CMake 3.20 or newer."
	STEP_TOTAL=$((STEP_TOTAL + 2))
fi
if [ "$DO_PLUGIN" = 1 ]; then
	STEP_TOTAL=$((STEP_TOTAL + 2))
fi

printf '%sueshm build%s %s(%s, tool %s)%s\n' "$C_BOLD" "$C_RESET" "$C_DIM" "$PLATFORM" "$CONFIG" "$C_RESET"

if [ "$CLEAN" = 1 ]; then
	clean_outputs
fi
if [ "$DO_TOOL" = 1 ]; then
	configure_tool
	compile_tool
fi
if [ "$DO_PLUGIN" = 1 ]; then
	locate_engine
	compile_plugin
fi

printf '\n%sBuild succeeded%s in %s\n' "$C_GREEN$C_BOLD" "$C_RESET" "$(fmt_secs "$SECONDS")"
