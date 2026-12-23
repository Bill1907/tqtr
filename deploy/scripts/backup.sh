#!/usr/bin/env bash
# Backs up the live SQLite database while the server runs, then keeps only the newest backups.
# Run by tqtr-backup.timer; see deploy/OPERATIONS.md.
set -euo pipefail
export LC_ALL=C
umask 077

db=${TQTR_DB:-/opt/tqtr/data/tqtr.db}
dir=${TQTR_BACKUP_DIR:-/var/backups/tqtr}
keep=${TQTR_BACKUP_KEEP:-14}
owner=${TQTR_DB_OWNER:-10001:10001} # the container's user

die() {
  echo "tqtr-backup: $*" >&2
  exit 1
}

[[ $keep =~ ^[1-9][0-9]*$ ]] || die "TQTR_BACKUP_KEEP must be a positive integer, got '$keep'"
command -v sqlite3 > /dev/null || die "sqlite3 is not installed (sudo apt install sqlite3)"
[[ -f $db ]] || die "no database at $db" # sqlite3 would create an empty one

# The container can leave journal files next to its database, and SQLite acts on them, up to deleting files
# they name. So SQLite runs as the container's user, who cannot enter $dir.
sql() { setpriv --reuid="${owner%:*}" --regid="${owner#*:}" --clear-groups sqlite3 "$@"; }

mkdir -p "$dir"
work=$dir.work
rm -rf "$work" # left by a killed run
mkdir "$work"
trap 'rm -rf "$work"' EXIT
chown "$owner" "$work"

# VACUUM INTO copies one read snapshot, including rows that are still only in the -wal file, and neither
# blocks the server nor restarts when it writes. Copying the files with cp guarantees none of that.
sql -cmd ".timeout 10000" "$db" "VACUUM INTO '$work/tqtr.db';"
[[ $(sql "$work/tqtr.db" "PRAGMA integrity_check;") == ok ]] || die "the copy failed integrity_check"
(($(sql "$work/tqtr.db" "PRAGMA user_version;") > 0)) || die "$db has no tqtr schema"

out=$dir/tqtr-$(date -u +%Y%m%dT%H%M%SZ).db.gz
gzip -c "$work/tqtr.db" > "$work/tqtr.db.gz"
mv "$work/tqtr.db.gz" "$out"
echo "tqtr-backup: wrote $out"

# The glob sorts by time and matches only names this script writes.
shopt -s nullglob
backups=("$dir"/tqtr-[0-9]*T[0-9]*Z.db.gz)
for ((i = 0; i < ${#backups[@]} - keep; i++)); do
  rm -f -- "${backups[i]}"
  echo "tqtr-backup: removed ${backups[i]}"
done
