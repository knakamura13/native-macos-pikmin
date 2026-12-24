#!/bin/bash
# Compiles the play-test plugin of one game against one worktree's build tree.
#
#   build_plugin.sh <worktree> <p1|p2> [--build-dir DIR] [--source DIR] [--force]
#
# Every *.cpp in tools/playtest/<game>/ (next to this script, or --source) is
# compiled with the defines, include paths and flags that CMake wrote for the
# game target of <worktree>/build/<game> (or --build-dir), so struct layouts
# match the binary. Configure is enough to compile; the finished game binary is
# used, when it exists, to list symbols that it does not export.
#
# The dylib goes to $PLAYTEST_CACHE, or to playtest/ in the build tree, and is
# only rebuilt when a source, a header it includes or the flags changed. Its
# path is the last line of the output.
set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
usage() { sed -n '2,14p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 5; }

[ $# -ge 2 ] || usage
worktree=$(cd "$1" && pwd); game=$2; shift 2
build_dir="$worktree/build/$game"; source_dir="$here/$game"; force=0
while [ $# -gt 0 ]; do
	case $1 in
	--build-dir) build_dir=$(cd "$2" && pwd); shift 2 ;;
	--source) source_dir=$(cd "$2" && pwd); shift 2 ;;
	--force) force=1; shift ;;
	*) usage ;;
	esac
done

case $game in
p1) target=pikmin_pc; binary="$build_dir/bin/nectar"; [ -e "$binary" ] || binary="$build_dir/bin/nectar-pal" ;;
p2) target=pikmin2_pc; binary="$build_dir/pikmin2_pc" ;;
*) usage ;;
esac

flags_make="$build_dir/CMakeFiles/$target.dir/flags.make"
if [ ! -f "$flags_make" ]; then
	echo "build_plugin: $flags_make does not exist. Build the worktree first: nbuild $worktree $game" >&2
	exit 5
fi
shopt -s nullglob
sources=("$source_dir"/*.cpp)
if [ ${#sources[@]} -eq 0 ]; then
	echo "build_plugin: no *.cpp in $source_dir" >&2
	exit 5
fi

# The first "NAME = ..." line of flags.make. Per-file lines have other names.
flag() { sed -n "s/^$1 = //p" "$flags_make" | head -1; }
# Warnings of the game headers would bury real errors, and the game's -Werror
# rules are not meant for this code.
cxxflags=$(flag CXX_FLAGS | sed -E 's/-W(all|extra)( |$)/ /g; s/-Werror(=[^ ]*)?//g')
all_flags="$(flag CXX_DEFINES) $(flag CXX_INCLUDES) $cxxflags"

cache_root=${PLAYTEST_CACHE:-$build_dir/playtest}
key=$(printf '%s\n%s\n%s\n' "$build_dir" "$source_dir" "$all_flags" | shasum -a 256 | cut -c1-16)
out_dir="$cache_root/plugin-$game-$key"
out="$out_dir/playtest_$game.dylib"
mkdir -p "$out_dir"

# One builder per output at a time. mkdir is atomic; a lock older than ten
# minutes belongs to a builder that died.
lock="$out_dir/.lock"
until mkdir "$lock" 2>/dev/null; do
	if [ -n "$(/usr/bin/find "$lock" -maxdepth 0 -mmin +10 2>/dev/null)" ]; then rmdir "$lock" 2>/dev/null || true; fi
	sleep 0.2
done
trap 'rmdir "$lock" 2>/dev/null || true' EXIT

# Is the object newer than its source and every header the last compile read?
fresh() { # object, depfile
	[ "$force" = 0 ] && [ -f "$1" ] && [ -f "$2" ] || return 1
	local dep
	while IFS= read -r dep; do
		[ -n "$dep" ] || continue
		[ -e "$dep" ] && [ ! "$dep" -nt "$1" ] || return 1
	done < <(tr -s ' \\\n' '\n' <"$2" | sed '1d')
	return 0
}

objects=(); relink=0
for src in "${sources[@]}"; do
	obj="$out_dir/$(basename "$src" .cpp).o"
	objects+=("$obj")
	if fresh "$obj" "$obj.d"; then continue; fi
	relink=1
	# shellcheck disable=SC2086
	/usr/bin/c++ $all_flags -O1 -g -w -fPIC -fvisibility=hidden -fvisibility-inlines-hidden \
		-I"$here/core" -MMD -MF "$obj.d" -MT obj -c "$src" -o "$obj.tmp"
	mv "$obj.tmp" "$obj"
done

if [ "$relink" = 1 ] || [ ! -f "$out" ]; then
	arch=$(printf '%s' "$cxxflags" | sed -nE 's/.*-arch ([a-z0-9_]+).*/\1/p')
	/usr/bin/c++ -dynamiclib ${arch:+-arch $arch} -undefined dynamic_lookup -o "$out.tmp" "${objects[@]}" \
		-framework OpenGL -install_name "$out"
	mv "$out.tmp" "$out"
fi

# A symbol that nobody defines makes dlopen fail inside the game. Say so now.
if [ -f "$binary" ]; then
	missing=$(comm -23 \
		<(nm -m -u "$out" | sed -nE 's/.*\(undefined\) (weak )?external ([^ ]+) \(dynamically looked up\).*/\2/p' | sort -u) \
		<(nm -g -U "$binary" | awk '{print $NF}' | sort -u) | sed -E '/^_SDL_/d')
	if [ -n "$missing" ]; then
		echo "build_plugin: the game binary does not export:" >&2
		printf '%s\n' "$missing" | c++filt | sed 's/^/  /' >&2
		exit 5
	fi
else
	echo "build_plugin: $binary is not built yet, symbols are unchecked" >&2
fi
echo "$out"
