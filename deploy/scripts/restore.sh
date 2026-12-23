#!/usr/bin/env bash
# Replaces the database with a backup written by backup.sh. Stop the server first; see deploy/OPERATIONS.md.
# Usage: sudo bash restore.sh /var/backups/tqtr/tqtr-<time>.db.gz
set -euo pipefail
umask 077

db=${TQTR_DB:-/opt/tqtr/data/tqtr.db}
owner=${TQTR_DB_OWNER:-10001:10001} # the container's user
container=tqtr-server

die() {
  echo "tqtr-restore: $*" >&2
  exit 1
}

(($# == 1)) || die "usage: restore.sh BACKUP.db.gz"
[[ -f $1 ]] || die "no backup at $1"

# Replacing the files under a running server corrupts the database, so an unreachable Docker also stops here.
running=$(docker ps --format '{{.Names}}') || die "cannot ask Docker whether $container is running"
if grep -qx "$container" <<< "$running"; then
  die "$container is running; stop it first: docker compose stop server"
fi

# The container can write to this directory, so root uses only names it could not have put a link at.
new=$(mktemp "$db.restore.XXXXXX")
trap 'rm -f "$new" "$new-wal" "$new-shm"' EXIT
gzip -dc "$1" > "$new" || die "$1 is damaged"
[[ $(sqlite3 "$new" "PRAGMA integrity_check;") == ok ]] || die "$1 failed integrity_check"
(($(sqlite3 "$new" "PRAGMA user_version;") > 0)) || die "$1 is not a tqtr database"
chown "$owner" "$new"

# The old -wal and -journal must leave with the old database: SQLite would apply them to the restored one.
old=$(dirname "$db")/before-restore-$(date -u +%Y%m%dT%H%M%SZ)
mkdir "$old"
for f in "$db" "$db-wal" "$db-shm" "$db-journal"; do
  if [[ -e $f || -L $f ]]; then mv "$f" "$old/"; fi
done
mv "$new" "$db"

echo "tqtr-restore: restored $1 to $db"
rmdir "$old" 2> /dev/null || echo "tqtr-restore: the previous database is in $old"
