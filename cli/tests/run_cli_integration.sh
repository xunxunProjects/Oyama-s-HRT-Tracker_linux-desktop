#!/usr/bin/env bash
set -euo pipefail

# End-to-end CLI test against a throwaway socket-only PostgreSQL cluster.

cli="${1:?usage: run_cli_integration.sh /path/to/oyama-hrt-cli}"
migrations="${2:?usage: run_cli_integration.sh CLI MIGRATIONS_DIR}"

if [[ -n "${PG_BINDIR:-}" ]]; then
    bindir="$PG_BINDIR"
elif command -v pg_config >/dev/null 2>&1; then
    bindir="$(pg_config --bindir)"
else
    bindir=""
fi

for tool in initdb pg_ctl; do
    if [[ -z "$bindir" || ! -x "$bindir/$tool" ]]; then
        echo "SKIP: PostgreSQL server binaries not found (set PG_BINDIR)" >&2
        exit 77
    fi
done

workdir="$(mktemp -d "${TMPDIR:-/tmp}/oyama-cli-test.XXXXXX")"
data="$workdir/data"
socket_dir="$workdir/socket"
mkdir -p "$socket_dir"
chmod 700 "$workdir" "$socket_dir"

cleanup() {
    if [[ -f "$data/postmaster.pid" ]]; then
        "$bindir/pg_ctl" -D "$data" -m immediate -w stop >/dev/null 2>&1 || true
    fi
    rm -rf "$workdir"
}
trap cleanup EXIT

port=$((56000 + RANDOM % 1000))
for _ in $(seq 1 20); do
    if [[ ! -e "$socket_dir/.s.PGSQL.$port" ]]; then
        break
    fi
    port=$((56000 + RANDOM % 1000))
done

"$bindir/initdb" -D "$data" -A trust --no-locale -E UTF8 --no-sync \
    >"$workdir/initdb.log" 2>&1
"$bindir/pg_ctl" -D "$data" -w \
    -o "-k $socket_dir -p $port -c listen_addresses= -c fsync=off -c synchronous_commit=off" \
    -l "$workdir/postgres.log" start >/dev/null

run_cli() {
    "$cli" --socket-dir "$socket_dir" --port "$port" --user "$(id -un)" \
        --dbname oyama_hrt_cli_test --migrations "$migrations" "$@"
}

run_cli_bounded() {
    timeout 10 "$cli" --socket-dir "$socket_dir" --port "$port" \
        --user "$(id -un)" --dbname oyama_hrt_cli_test \
        --migrations "$migrations" "$@"
}

init_output="$(run_cli db init)"
grep -q 'created database oyama_hrt_cli_test' <<<"$init_output"
grep -q 'schema version 3' <<<"$init_output"
grep -q 'applied 3 migration(s)' <<<"$init_output"

ping_output="$(run_cli db ping)"
grep -q $'database\toyama_hrt_cli_test' <<<"$ping_output"

status_output="$(run_cli db status)"
grep -q $'1\tapplied\tok\tinitial_schema' <<<"$status_output"
grep -q $'2\tapplied\tok\tsettings_timestamps' <<<"$status_output"

phrase="correct horse battery staple"
grep -qx 'uninitialized' <<<"$(run_cli vault status)"
if printf '%s\n' "$phrase" | run_cli vault setup --phrase-stdin \
    --kdf-ops 1 --kdf-mem 8388608 >/dev/null 2>&1; then
    echo "weak KDF setup was accepted without --allow-weak-kdf" >&2
    exit 1
fi
printf '%s\n' "$phrase" | run_cli vault setup --phrase-stdin \
    --kdf-ops 1 --kdf-mem 8388608 --allow-weak-kdf >/dev/null
grep -qx 'locked' <<<"$(run_cli vault status)"

settings_output="$(printf '%s\n' "$phrase" | \
    run_cli --phrase-stdin settings set --weight 70 --birth-year 1990 \
        --calibration mipd --history-mode retrospective)"
grep -q $'body_weight_kg\t70' <<<"$settings_output"
grep -q $'birth_year\t1990' <<<"$settings_output"
grep -q $'calibration_method\tmipd' <<<"$settings_output"

dose_output="$(printf '%s\n' "$phrase" | \
    run_cli --phrase-stdin doses add --mode transfem --route oral --ester E2 \
        --dose-mg 2 --time-h 480000)"
grep -q '^added ' <<<"$dose_output"
dose_id="${dose_output#added }"

list_output="$(printf '%s\n' "$phrase" | \
    run_cli --phrase-stdin doses list --mode transfem)"
grep -q "$dose_id" <<<"$list_output"
grep -q $'oral\tE2\t480000' <<<"$list_output"

printf '%s\n' "$phrase" | \
    run_cli --phrase-stdin doses remove --id "$dose_id" >/dev/null
list_output="$(printf '%s\n' "$phrase" | \
    run_cli --phrase-stdin doses list --mode transfem)"
if grep -q "$dose_id" <<<"$list_output"; then
    echo "dose was not removed" >&2
    exit 1
fi

backup_path="$workdir/after-delete.json"
printf '%s\n' "$phrase" | \
    run_cli --phrase-stdin backup export "$backup_path" --plaintext >/dev/null
grep -q '"deletions"' "$backup_path"
grep -q '"events"' "$backup_path"

if printf '%s\n' "$phrase" | run_cli --phrase-stdin doses add \
    --mode transfem --route oral --ester E2 --dose-mg 1 --time-h 1 \
    --updated-at 0 >/dev/null 2>&1; then
    echo "zero updatedAt was accepted" >&2
    exit 1
fi
if printf '%s\n' "$phrase" | run_cli --phrase-stdin doses add \
    --mode transfem --route oral --ester E2 --dose-mg 1 --time-h 1 \
    --updated-at -1 >/dev/null 2>&1; then
    echo "negative updatedAt was accepted" >&2
    exit 1
fi
if printf '%s\n' "$phrase" | run_cli --phrase-stdin doses add \
    --mode transfem --route oral --ester E2 --dose-mg 1 --time-h 1 \
    --created-at -5 >/dev/null 2>&1; then
    echo "negative createdAt was accepted" >&2
    exit 1
fi
if printf '%s\n' "$phrase" | run_cli --phrase-stdin settings set \
    --updated-at 0 >/dev/null 2>&1; then
    echo "zero settings updatedAt was accepted" >&2
    exit 1
fi
if printf '%s\n' "$phrase" | run_cli --phrase-stdin settings set \
    --pk-params-updated-at -1 >/dev/null 2>&1; then
    echo "negative pk-params updatedAt was accepted" >&2
    exit 1
fi

{
    printf '{"x":"'
    head -c 1048577 /dev/zero | tr '\0' 'a'
    printf '"}'
} >"$workdir/huge-extras.json"
if printf '%s\n' "$phrase" | run_cli --phrase-stdin doses add \
    --mode transfem --route oral --ester E2 --dose-mg 1 --time-h 1 \
    --extras "@$workdir/huge-extras.json" >/dev/null 2>&1; then
    echo "oversized extras file was accepted" >&2
    exit 1
fi

{
    printf '{"x":'
    head -c 100000 /dev/zero | tr '\0' '['
    head -c 100000 /dev/zero | tr '\0' ']'
    printf '}'
} >"$workdir/deep-extras.json"
if printf '%s\n' "$phrase" | run_cli --phrase-stdin doses add \
    --mode transfem --route oral --ester E2 --dose-mg 1 --time-h 1 \
    --extras "@$workdir/deep-extras.json" 2>"$workdir/deep.err"; then
    echo "deep extras file was accepted" >&2
    exit 1
fi
grep -q "nested too deeply" "$workdir/deep.err"
if printf '%s\n' "$phrase" | run_cli --phrase-stdin settings set \
    --pk-params "@$workdir/deep-extras.json" >/dev/null 2>&1; then
    echo "deep pk-params file was accepted" >&2
    exit 1
fi

set +e
printf '%s\n' "$phrase" | run_cli_bounded --phrase-stdin doses add \
    --mode transfem --route oral --ester E2 --dose-mg 1 --time-h 1 \
    --extras @/dev/zero >/dev/null 2>&1
stream_status=$?
set -e
if [ "$stream_status" -eq 0 ] || [ "$stream_status" -eq 124 ]; then
    echo "unbounded stream @FILE was not rejected" >&2
    exit 1
fi

echo "cli_integration: ok"
