#!/bin/sh
# Use the same isolated server as openldap.qtest. Only an absent Oracle module is optional.
set -eu
cd "$(dirname "$0")"
qore_bin=${QORE_BIN:-qore}
if ! output=$("$qore_bin" -l oracle -X 1 2>&1); then
    case "$output" in
        *"feature 'oracle' is not builtin and no module with this name could be found"*)
            echo "Skipping Oracle load order test (oracle module absent)"
            exit 0 ;;
    esac
    printf '%s\n' "$output" >&2
    exit 1
fi
"$qore_bin" -l oracle -l openldap OracleLoadOrder.q
"$qore_bin" -l openldap -l oracle OracleLoadOrder.q
