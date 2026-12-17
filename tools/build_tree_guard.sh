#!/bin/bash
# Claude Code PreToolUse(Bash) hook. The repository keeps exactly the CMake trees
# Build/msvc-debug, Build/msvc-release and Build/msvc-core; exit 2 rejects a
# command that would configure any other binary directory.
command=$(grep -oE '"command"[[:space:]]*:[[:space:]]*"([^"\\]|\\.)*"' | head -n 1 |
    sed -E 's/^"command"[[:space:]]*:[[:space:]]*"//; s/"$//; s/\\"/"/g; s/\\\\/\\/g')
printf '%s' "$command" | grep -qiE '(^|[^[:alnum:]_-])cmake(\.exe|\.ps1)?([^[:alnum:]_-]|$)' || exit 0

root=$(printf '%s' "${CLAUDE_PROJECT_DIR:-$(dirname "$0")/..}" | tr '\\' '/' | tr '[:upper:]' '[:lower:]')
msys_root=$(printf '%s' "$root" | sed -E 's|^([a-z]):|/\1|')
rejected=

while IFS= read -r directory; do
    [ -n "$directory" ] || continue
    path=$(printf '%s' "$directory" | tr '\\' '/' | tr '[:upper:]' '[:lower:]' | sed -E 's|/+$||; s|^\./||')
    path=${path#"$root/"}
    path=${path#"$msys_root/"}
    case "$path" in
        build/msvc-debug|build/msvc-release|build/msvc-core) ;;
        *) rejected="$rejected -B $directory" ;;
    esac
done < <(printf '%s' "$command" |
    grep -oE "(^|[[:space:]])-B[[:space:]]*(\"[^\"]*\"|'[^']*'|[^[:space:]\"';&|)]+)" |
    sed -E "s/^[[:space:]]*-B[[:space:]]*//; s/^[\"']//; s/[\"']$//")

while IFS= read -r preset; do
    case "$preset" in
        ''|msvc-debug|msvc-release|msvc-core|verify|verify-core) ;;
        *) rejected="$rejected --preset $preset" ;;
    esac
done < <(printf '%s' "$command" |
    grep -oE -- "--preset[= ]+(\"[^\"]*\"|'[^']*'|[^[:space:]\"';&|)]+)" |
    sed -E "s/^--preset[= ]+//; s/^[\"']//; s/[\"']$//")

[ -z "$rejected" ] && exit 0
echo "Blocked:$rejected. Only Build/msvc-debug, Build/msvc-release and Build/msvc-core may exist. Use tools/hs build [targets] [-Release] (one shared tree under a lock) or tools/hs verify." >&2
exit 2
