#!/bin/sh
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
case "${HOME-}" in /*) [ "$HOME" != / ] || exit 1;; *) echo 'HOME must be absolute.' >&2; exit 1;; esac
for path in "${XDG_DATA_HOME:-$HOME/.local/share}" "${XDG_CACHE_HOME:-$HOME/.cache}"; do
    case "$path" in /*) ;; *) echo 'XDG directories must be absolute.' >&2; exit 1;; esac
done
root=${IOQL_STEAM_ROOT:-"$HOME/.steam/root"}
runtime=${IOQL_RUNTIME_DIR-}
if [ -z "$runtime" ]; then
    path="${XDG_DATA_HOME:-$HOME/.local/share}/ioql-headless/runtime"
    if [ -d "$path" ]; then runtime=$path; fi
fi
mode=${1:---once}
case "$mode" in --once|--hold|--service-check|--service-resident|--service-start|--service-hold|--managed|--check|--prepare|--compat-report) ;; *) echo 'Usage: ./run.sh [--once|--hold|--service-check|--service-resident|--service-start|--service-hold|--check|--prepare|--compat-report]' >&2; exit 2;; esac
if [ "$mode" = --managed ]; then
    [ "$#" -eq 2 ] || exit 2
    ready_fd=$2
    case "$ready_fd" in ""|*[!0-9]*) exit 2;; esac
else
    [ "$#" -le 1 ] || exit 2
fi
[ -x "$here/ioql-native-host" ] || { echo 'Run make first.' >&2; exit 1; }
case "$root" in /*) ;; *) echo 'Steam root must be absolute.' >&2; exit 1;; esac
case "$runtime" in ''|/*) ;; *) echo 'Runtime directory must be absolute.' >&2; exit 1;; esac
root=$(CDPATH= cd -- "$root" && pwd -P) || { echo 'Steam root not found.' >&2; exit 1; }
if [ -n "$runtime" ]; then
    runtime=$(CDPATH= cd -- "$runtime" && pwd -P) || { echo 'Configured private runtime not found.' >&2; exit 1; }
fi
case "$root:$runtime" in *'
'*) echo 'Newline in library path.' >&2; exit 1;; esac
case "$root$runtime" in *:*) echo 'Colon in library path.' >&2; exit 1;; esac
unset LD_PRELOAD LD_AUDIT SteamAppId SteamGameId
offline_host() ( unset LD_LIBRARY_PATH LD_PRELOAD LD_AUDIT; exec "$here/ioql-native-host" "$@" )
# The original known full-file hashes remain the only trust anchors. A local
# proof can show that an updated file has the same protected ELF prefix as a
# known build; no hash or method address from an editable cache is trusted.
proof_root="${XDG_DATA_HOME:-$HOME/.local/share}/ioql-headless/compatibility-v1"
case "$proof_root" in /*) ;; *) echo 'XDG_DATA_HOME must be absolute.' >&2; exit 1;; esac
client_file="$root/steamrt64/steamclient.so"
service_file="$root/steamrt64/steamservice.so"
for file in "$client_file" "$service_file"; do
    [ -f "$file" ] || { echo "Missing Steam library: $file. Repair Steam, then run ioql --prepare." >&2; exit 1; }
done
# Hash each library in both passes, but invoke the utility once per pass.
# Constant relative names avoid GNU sha256sum's escaped-path output when the
# Steam root contains a backslash. Reject incomplete or malformed results.
hash_pair() (
    cd -- "$root/steamrt64" && exec sha256sum -- steamclient.so steamservice.so
)
pair=$(hash_pair) || { echo 'Cannot hash Steam libraries.' >&2; exit 3; }
client=${pair%% *}
second=${pair#*'
'}
service=${second%% *}
case "$client$service" in *[!0123456789abcdef]*) echo 'Malformed Steam library digest.' >&2; exit 3;; esac
[ "${#client}" -eq 64 ] && [ "${#service}" -eq 64 ] &&
    [ "$pair" = "$client  steamclient.so
$service  steamservice.so" ] || { echo 'Incomplete or malformed Steam library digest.' >&2; exit 3; }
# A proof directory stores ONLY the trailing original file bytes outside all
# ELF program segments and mapped pages, plus the original prefix length.
# Reconstruct the original full-file hash from the candidate's prefix and
# that tail. Altered code/data, ELF headers or layout cannot pass this check.
prove_component() (
    set -eu
    file=$1; actual=$2; expected=$3; proof=$4
    [ "$actual" != "$expected" ] || exit 0
    [ -d "$proof" ] && [ ! -L "$proof" ] && [ -O "$proof" ] || exit 1
    [ -f "$proof/prefix" ] && [ ! -L "$proof/prefix" ] && [ -O "$proof/prefix" ] || exit 1
    [ -f "$proof/tail" ] && [ ! -L "$proof/tail" ] && [ -O "$proof/tail" ] || exit 1
    [ "$(wc -c < "$proof/prefix")" -le 32 ] && [ "$(wc -c < "$proof/tail")" -le 67108864 ] || exit 1
    IFS= read -r old_prefix < "$proof/prefix" || exit 1
    layout=$(offline_host --compat-prefix "$file") || exit 1
    set -- $layout
    [ "$#" -eq 3 ] || exit 1
    prefix=$1; protected_end=$3
    [ "$prefix" = "$old_prefix" ] || exit 1
    original_size=$((prefix+$(wc -c < "$proof/tail")))
    original_prefix=$protected_end
    [ "$original_size" -ge "$protected_end" ] || original_prefix=$original_size
    [ "$prefix" -eq "$original_prefix" ] || exit 1
    reconstructed=$( { head -c "$prefix" -- "$file" && cat -- "$proof/tail"; } | sha256sum ) || exit 1
    [ "${reconstructed%% *}" = "$expected" ]
)
seed_component() (
    set -eu
    umask 077
    file=$1; expected=$2; dest=$3
    layout=$(offline_host --compat-prefix "$file") || exit 1
    set -- $layout
    [ "$#" -eq 3 ] || exit 1
    prefix=$1; size=$2
    [ "$((size-prefix))" -le 67108864 ] || { echo 'Compatibility proof exceeds 64 MiB tail limit.' >&2; exit 1; }
    parent=$(dirname -- "$dest")
    mkdir -p -- "$parent"
    [ ! -L "$parent" ] && [ -d "$parent" ] && [ -O "$parent" ] || exit 1
    chmod 700 -- "$parent"
    [ ! -e "$dest" ] && [ ! -L "$dest" ] || exit 0
    scratch=$(mktemp -d "$parent/.seed.XXXXXX")
    trap 'rm -rf -- "$scratch"' EXIT
    trap 'exit 1' HUP INT TERM
    printf '%s\n' "$prefix" > "$scratch/prefix"
    tail -c "+$((prefix+1))" -- "$file" > "$scratch/tail"
    [ "$(wc -c < "$scratch/tail")" -eq "$((size-prefix))" ] || exit 1
    reconstructed=$( { head -c "$prefix" -- "$file" && cat -- "$scratch/tail"; } | sha256sum ) || exit 1
    [ "${reconstructed%% *}" = "$expected" ] || exit 1
    # Rename the complete proof directory; never overwrite a prior proof.
    if [ ! -e "$dest" ] && [ ! -L "$dest" ]; then mv -T --no-clobber -- "$scratch" "$dest"; fi
)
profile=''; match_kind=''
if profile=$(offline_host --match-build "$client" "$service"); then
    match_kind=exact
else
    # Shell executes only the existing host's offline CLI. Unknown Valve files
    # are read as data, never loaded in a process for discovery.
    profiles=$(offline_host --list-builds)
    profile=$(printf '%s\n' "$profiles" | while read -r id known_client known_service; do
        [ -n "$id" ] || continue
        if prove_component "$client_file" "$client" "$known_client" "$proof_root/$id/client" &&
           prove_component "$service_file" "$service" "$known_service" "$proof_root/$id/service"; then
            printf '%s\n' "$id"; break
        fi
    done)
    [ -z "$profile" ] || match_kind=equivalent
fi
if [ "$mode" = --compat-report ]; then
    printf '%s\n' 'IOQL compatibility report v1 (static inspection only)' 'Platform: Linux x86-64' "Client SHA256: $client" "Service SHA256: $service" "Profile: ${profile:-unsupported}" "Match: ${match_kind:-none}"
    offline_host --inventory "$root" "$runtime" "$profile" "$mode" || exit 3
    offline_host --compat-inspect "$client_file" client || exit 3
    offline_host --compat-inspect "$service_file" service || exit 3
    exit 0
fi
if [ "$mode" = --check ]; then offline_host --inventory "$root" "$runtime" "$profile" "$mode" || exit 3; fi
if [ -z "$profile" ]; then
    printf '%s\n' 'Unsupported Steam library build. Install an IOQL release supporting these hashes.' "Client SHA256: $client" "Service SHA256: $service" 'Run ioql --compat-report for build details.' >&2
    exit 3
fi
export IOQL_STEAM_ROOT="$root" IOQL_BUILD_PROFILE="$profile" IOQL_MATCH_KIND="$match_kind"
export IOQL_RUNTIME_DIR="$runtime"
if [ "$match_kind" = equivalent ]; then
    printf '%s\n' 'Compatibility: equivalent ELF image.'
fi
# Only the user's selected executable can be invoked, and only to copy a
# small allowlist of missing shared libraries into a private directory.
# Never run Steam, the game or the host inside Conty.
export LD_LIBRARY_PATH="${runtime:+$runtime:}$root/steamrt64"
printf '%s\n' "Supported profile: $profile"
conty=${IOQL_CONTY_SCRIPT-}
preferred="${XDG_DATA_HOME:-$HOME/.local/share}/ioql-headless/runtime"
stage=''
trap 'if [ -n "$stage" ]; then rm -rf -- "$stage"; fi' EXIT
trap 'exit 1' HUP INT TERM
resolved_objects=''
for round in 1 2 3 4 5 6 7; do
    missing=''
    for lib in steamclient.so steamservice.so libvideo.so; do
        [ -f "$root/steamrt64/$lib" ] || { echo "$lib missing. Repair Steam, then run ioql --prepare." >&2; exit 1; }
        result=$(ldd "$root/steamrt64/$lib" 2>&1) || { printf '%s\n' "$result" >&2; exit 1; }
        # One parser for both version failures and missing SONAMEs. A version
        # failure is never treated as a missing library/import candidate.
        if ! names=$(printf '%s\n' "$result" | awk '
            /version .* not found/ {print; bad=1; next}
            $2 == "=>" && $3 == "not" && $4 == "found" {print $1}
            END {if(bad) exit 1}'); then
            printf '%s\n' "$names" >&2
            echo "$lib ABI mismatch; dependencies incomplete." >&2; exit 1
        fi
        if [ "$mode" = --check ]; then
            # ldd is a prospective loader trace, not an observed live process.
            # Preserve spaces within the path; strip only the address suffix.
            paths=$(printf '%s\n' "$result" | awk '
                /[[:space:]]\(0x[[:xdigit:]]+\)[[:space:]]*$/ {
                    sub(/^[^=]*=>[[:space:]]*/, ""); sub(/^[[:space:]]*/, "");
                    sub(/[[:space:]]+\(0x[[:xdigit:]]+\)[[:space:]]*$/, "");
                    if (substr($0,1,1)=="/") print
                }')
            resolved_objects="$resolved_objects
$paths"
        fi
        if [ -n "$names" ]; then
            missing="${missing}${missing:+
}$names"
        fi
    done
    if [ -n "$missing" ]; then missing=$(printf '%s\n' "$missing" | sort -u); fi
    if [ "$mode" = --check ]; then
        printf '%s\n' 'Resolved Steam/runtime dependencies (ldd trace, not live mappings):'
        printf '%s\n' "$resolved_objects" "$client_file" "$service_file" "$root/steamrt64/libvideo.so" | sort -u | while IFS= read -r path; do
            [ -n "$path" ] || continue
            canonical=$(readlink -f -- "$path") || continue
            case "$canonical" in "$root"/*) ;; *)
                [ -n "$runtime" ] || continue
                case "$canonical" in "$runtime"/*) ;; *) continue;; esac;;
            esac
            if [ "$canonical" = "$(readlink -f -- "$client_file")" ] || [ "$canonical" = "$(readlink -f -- "$service_file")" ]; then
                printf 'pinned target: %s\n' "$canonical"
            else
                printf 'unpinned: %s\n' "$canonical"
            fi
        done
    fi
    [ -n "$missing" ] || break
    printf 'Missing native libraries:\n%s\n' "$missing" >&2
    if [ "$mode" != --prepare ] || [ -z "$conty" ]; then
        echo 'Native dependencies incomplete. Install compatible system libraries or set a trusted Conty script in ioql --settings, then run ioql --prepare.' >&2
        exit 1
    fi
    [ "$round" -lt 7 ] || { echo 'Dependency import did not converge.' >&2; exit 1; }
    case "$conty" in /*) ;; *) echo 'Conty script must be an absolute path.' >&2; exit 1;; esac
    [ -f "$conty" ] && [ -x "$conty" ] || { echo 'Configured Conty script missing or not executable.' >&2; exit 1; }
    # Do not overwrite files or write to externally configured runtime locations.
    [ -n "$runtime" ] || runtime="$preferred"
    case "$runtime" in "$preferred") ;; *) echo 'Custom runtime requires manual dependency maintenance.' >&2; exit 1;; esac
    umask 077
    mkdir -p -- "$runtime"
    [ ! -L "$runtime" ] && [ -d "$runtime" ] && [ -O "$runtime" ] || { echo 'Unsafe private runtime directory.' >&2; exit 1; }
    chmod 700 -- "$runtime"
    stage=$(mktemp -d "$runtime/.import.XXXXXX")
    set -f
    # Whitespace splitting is deliberate; each name must match the exact allowlist.
    set -- $missing
    for lib in "$@"; do
        case "$lib" in libpulse.so.0|libpulsecommon-17.0.so|libnm.so.0|libsndfile.so.1|libsystemd.so.0|libasyncns.so.0|libFLAC.so.12|libopus.so.0|libmpg123.so.0|libmp3lame.so.0|libva.so.2) ;;
            *) echo "Unrecognized dependency $lib; install it manually." >&2; exit 1;; esac
        [ ! -e "$runtime/$lib" ] && [ ! -L "$runtime/$lib" ] || { echo "Existing $lib cannot be replaced automatically." >&2; exit 1; }
    done
    printf '%s\n' 'Importing missing libraries from Conty.'
    (
        unset LD_LIBRARY_PATH LD_PRELOAD LD_AUDIT
        timeout --signal=TERM --kill-after=3s 60s "$conty" sh -c '
            set -eu
            dest=$1; shift
            for lib in "$@"; do
                case "$lib" in
                    libpulsecommon-17.0.so) src=/usr/lib/pulseaudio/$lib ;;
                    libpulse.so.0|libnm.so.0|libsndfile.so.1|libsystemd.so.0|libasyncns.so.0|libFLAC.so.12|libopus.so.0|libmpg123.so.0|libmp3lame.so.0|libva.so.2) src=/usr/lib/$lib ;;
                    *) exit 1;;
                esac
                cp -L -- "$src" "$dest/$lib"
            done
        ' sh "$stage" "$@" </dev/null
    ) || { echo 'Conty dependency import failed.' >&2; exit 1; }
    for lib in "$@"; do
        [ -f "$stage/$lib" ] && [ ! -L "$stage/$lib" ] || { echo "Missing imported $lib" >&2; exit 1; }
        magic=$(od -An -tx1 -N7 "$stage/$lib" | tr -d '[:space:]')
        type=$(od -An -tx1 -j16 -N4 "$stage/$lib" | tr -d '[:space:]')
        [ "$magic" = 7f454c46020101 ] && [ "$type" = 03003e00 ] || { echo "Imported $lib is not a little-endian x86-64 ELF shared object." >&2; exit 1; }
    done
    for lib in "$@"; do
        chmod 600 -- "$stage/$lib"
        # Hard link makes the no-overwrite publication atomic for each file.
        ln -- "$stage/$lib" "$runtime/$lib"
    done
    rm -rf -- "$stage"; stage=''
    export LD_LIBRARY_PATH="$runtime:$root/steamrt64"
    export IOQL_RUNTIME_DIR="$runtime"
    set +f
done
# An update during dependency preparation invalidates the selected profile.
# This reduces the existing check/use race, but do not update Steam concurrently.
pair_now=$(hash_pair) || { echo 'Cannot rehash Steam libraries; restart IOQL.' >&2; exit 3; }
[ "$pair_now" = "$pair" ] || { echo 'Steam libraries changed during preflight; restart IOQL.' >&2; exit 3; }
# Capture the local proof while the exact tested binaries are still installed.
# --check is strictly read-only. A failed proof capture never enables an
# unknown build or prevents use of an exact supported hash pair.
if [ "$match_kind" = exact ]; then
    if [ "$mode" = --prepare ]; then
        if [ ! -d "$proof_root/$profile/client" ] || [ ! -d "$proof_root/$profile/service" ]; then
            if seed_component "$client_file" "$client" "$proof_root/$profile/client" &&
               seed_component "$service_file" "$service" "$proof_root/$profile/service"; then
                echo 'Compatibility proof saved.'
            else
                echo 'Could not save compatibility proof.' >&2
            fi
        fi
    elif [ "$mode" = --check ] && { [ ! -d "$proof_root/$profile/client" ] || [ ! -d "$proof_root/$profile/service" ]; }; then
        echo 'Run ioql --prepare to save the compatibility proof.'
    fi
fi
printf '%s\n' 'Native runtime: dependency preflight passed'
if [ "$mode" = --check ] || [ "$mode" = --prepare ]; then exit 0; fi
if [ "$mode" = --service-check ]; then
    status=0
    for check in --service-base --service-namespace; do
        timeout --signal=TERM --kill-after=3s 15s "$here/ioql-native-host" "$check" || status=1
    done
    exit "$status"
fi
case "$mode" in
    --managed|--hold|--once)
        # Conservative automatic defaults. Respect ordinary process-wide glibc
        # environment settings if the user already has them; IOQL does not
        # offer allocator profiles. The game is launched by a separate parent.
        export MALLOC_ARENA_MAX="${MALLOC_ARENA_MAX:-2}"
        export MALLOC_TRIM_THRESHOLD_="${MALLOC_TRIM_THRESHOLD_:-131072}";;
esac
if [ "$mode" = --once ] || [ "$mode" = --service-resident ] || [ "$mode" = --service-start ]; then
    exec timeout --foreground --signal=TERM --kill-after=10s 110s "$here/ioql-native-host" "$mode"
fi
if [ "$mode" = --managed ]; then
    exec "$here/ioql-native-host" "$mode" "$ready_fd"
fi
exec "$here/ioql-native-host" "$mode"
