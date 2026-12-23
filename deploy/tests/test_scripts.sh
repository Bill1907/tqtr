#!/usr/bin/env bash
# Tests backup.sh, restore.sh and healthcheck.sh in a temporary directory. docker and curl are stubs;
# sqlite3 is real. Touches nothing outside the temporary directory.
# Usage: bash deploy/tests/test_scripts.sh   (needs sqlite3 and gzip)
# With sudo the scripts really switch to the container's user; otherwise that step is a stub.
set -uo pipefail

scripts=$(cd "$(dirname "${BASH_SOURCE[0]}")/../scripts" && pwd)
root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
failed=0

real_sqlite3=$(command -v sqlite3) || { echo "sqlite3 is required" >&2; exit 1; }
owner=$(id -u):$(id -g)
if ((EUID == 0)); then owner=10001:10001; fi
chmod 755 "$root"

begin() {
  name=$1
  w=$root/case
  rm -rf "$w"
  mkdir -p "$w/bin" "$w/data" "$w/backups" "$w/run"
  chmod 700 "$w/backups"
  chown "$owner" "$w/data"
  before=$failed
  stub setpriv <<EOF
[[ "\$1 \$2 \$3" == "--reuid=${owner%:*} --regid=${owner#*:} --clear-groups" ]] || exit 1
export AS_SERVER=1
((EUID == 0)) && exec /usr/bin/setpriv "\$@"
shift 3
exec "\$@"
EOF
}
end() { if ((failed == before)); then echo "[PASS] $name"; else echo "[FAIL] $name"; fi; }
check() {
  if ! "$@"; then
    failed=$((failed + 1))
    echo "  line ${BASH_LINENO[0]}: failed: $*"
  fi
}
not() { ! "$@"; }
eq() { [[ $1 == "$2" ]] || { echo "  got '$1', expected '$2'"; false; }; }

stub() { # stub NAME <<body
  { echo '#!/usr/bin/env bash'; cat; } > "$w/bin/$1"
  chmod +x "$w/bin/$1"
}
run() { # run SCRIPT [ARGS...]: output in $w/out, exit code returned
  local script=$1
  shift
  env PATH="$(cd "$w/bin" && pwd):$PATH" CASE_DIR="$w" \
    TQTR_DB="$w/data/tqtr.db" TQTR_BACKUP_DIR="$w/backups" TQTR_BACKUP_KEEP="${keep:-14}" \
    TQTR_DB_OWNER="$owner" \
    TQTR_ENV_FILE="$w/env" RUNTIME_DIRECTORY="$w/run" \
    bash "$scripts/$script" "$@" > "$w/out" 2>&1
}

make_db() { # make_db FILE ROWS
  sqlite3 "$1" "PRAGMA journal_mode=WAL; CREATE TABLE a(v); CREATE TABLE b(v); PRAGMA user_version=1;" > /dev/null
  sqlite3 "$1" "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i < $2)
    INSERT INTO a SELECT i FROM n; INSERT INTO b SELECT v FROM a;"
  chown "$owner" "$1"
}
rows() { sqlite3 "$1" "SELECT count(*) FROM a;"; }
hold_open() { # hold_open DB SQL: runs SQL and keeps the connection open until release
  { echo "$2"; while [[ ! -e $w/release ]]; do sleep 0.1; done; } | sqlite3 "$1" > /dev/null &
  holder=$!
}
release() {
  touch "$w/release"
  wait "$holder"
}
backups() { find "$w/backups" -name 'tqtr-*.db.gz' | sort; }
newest() { backups | tail -n 1; }
unpack() { gzip -dc "$1" > "$2"; }

# --- backup -----------------------------------------------------------------------------------------------

begin "backup taken while the server writes is consistent and includes rows that are only in the WAL"
db=$w/data/tqtr.db
make_db "$db" 1
(
  echo "PRAGMA wal_autocheckpoint=0;"
  while [[ ! -e $w/stop ]]; do
    echo "BEGIN IMMEDIATE; INSERT INTO a VALUES(hex(randomblob(400))); INSERT INTO b VALUES(hex(randomblob(400))); COMMIT;"
  done
) | sqlite3 "$db" > /dev/null &
writer=$!
while (($(rows "$db") < 50)); do sleep 0.1; done
for i in 1 2 3; do
  committed=$(rows "$db")
  check run backup.sh
  unpack "$(newest)" "$w/copy.db"
  check eq "$(sqlite3 "$w/copy.db" 'PRAGMA integrity_check;')" ok
  check eq "$(sqlite3 "$w/copy.db" 'SELECT (SELECT count(*) FROM a) - (SELECT count(*) FROM b);')" 0
  check test "$(rows "$w/copy.db")" -ge "$committed"
  check eq "$(sqlite3 "$w/copy.db" 'PRAGMA user_version;')" 1
  sleep 1
done
check test "$(rows "$db")" -gt "$committed" # the writer really was running
cp "$db" "$w/main-file-only.db"
check test "$(rows "$w/main-file-only.db")" -lt "$committed" # and a plain cp would have lost rows
touch "$w/stop"
wait "$writer"
check eq "$(find "$w/backups" -mindepth 1 | grep -vc '\.db\.gz$')" 0
end

begin "only the newest KEEP backups stay and other files are left alone"
make_db "$w/data/tqtr.db" 1
for d in 01 02 03 04; do echo old > "$w/backups/tqtr-202001${d}T000000Z.db.gz"; done
echo mine > "$w/backups/notes.txt"
echo mine > "$w/backups/tqtr-before-upgrade.db.gz"
keep=3 check run backup.sh
check eq "$(find "$w/backups" -name 'tqtr-2020*' | sort | xargs -n1 basename | tr '\n' ' ')" \
  "tqtr-20200103T000000Z.db.gz tqtr-20200104T000000Z.db.gz "
check test -e "$w/backups/notes.txt"
check test -e "$w/backups/tqtr-before-upgrade.db.gz"
end

begin "a failed backup exits non-zero and removes nothing"
for d in 01 02 03; do echo old > "$w/backups/tqtr-202001${d}T000000Z.db.gz"; done
keep=1 check not run backup.sh # no database
check not test -e "$w/data/tqtr.db"
: > "$w/data/tqtr.db" # empty database
keep=1 check not run backup.sh
rm -f "$w/data/tqtr.db"
make_db "$w/data/tqtr.db" 5000
dd if=/dev/urandom of="$w/data/tqtr.db" bs=4096 seek=3 count=8 conv=notrunc 2> /dev/null # damaged pages
keep=1 check not run backup.sh
rm -f "$w/data"/tqtr.db*
make_db "$w/data/tqtr.db" 1
keep=0 check not run backup.sh
check eq "$(find "$w/backups" -mindepth 1 | wc -l | tr -d ' ')" 3
end

begin "backup opens the container's database without root's rights and away from the other backups"
make_db "$w/data/tqtr.db" 5
# Root's sqlite3 would act on whatever journal the container left there, up to deleting files it names.
printf '%s\n' '#!/usr/bin/env bash' \
  '[[ ${AS_SERVER:-} == 1 && "$*" != *"$CASE_DIR/backups/"* ]] || { echo "$*" >> "$CASE_DIR/as-root"; exit 1; }' \
  "exec '$real_sqlite3' \"\$@\"" > "$w/bin/sqlite3"
chmod +x "$w/bin/sqlite3"
check run backup.sh
check not test -e "$w/as-root"
check eq "$(backups | wc -l | tr -d ' ')" 1
end

begin "a killed backup leaves no copy of the database behind once the next one has run"
make_db "$w/data/tqtr.db" 5
stub gzip <<'EOF'
kill -9 $PPID
EOF
check not run backup.sh
rm "$w/bin/gzip"
check run backup.sh
check eq "$(find "$w" -name tqtr.db | grep -vc '/data/tqtr.db$')" 0
check eq "$(backups | wc -l | tr -d ' ')" 1
end

# --- restore ----------------------------------------------------------------------------------------------

stub_docker_ps() { # names of running containers
  printf '%s\n' "$@" > "$w/running"
  stub docker <<'EOF'
[[ $1 == ps ]] && cat "$CASE_DIR/running"
EOF
}

begin "restore brings the backup back, ignoring the WAL left by a crashed server"
stub_docker_ps tqtr-cloudflared
db=$w/data/tqtr.db
make_db "$db" 10
check run backup.sh
# Later rows that exist only in the WAL, copied while a connection is open: what a killed server leaves.
mkdir "$w/live"
cp "$db" "$w/live/tqtr.db"
hold_open "$w/live/tqtr.db" \
  "PRAGMA wal_autocheckpoint=0; INSERT INTO a SELECT v FROM a; INSERT INTO a SELECT v FROM a;"
while (($(rows "$w/live/tqtr.db") < 40)); do sleep 0.1; done
cp "$w/live/tqtr.db" "$w/live/tqtr.db-wal" "$w/data/"
release
check test -s "$db-wal"
check run restore.sh "$(newest)"
check not test -e "$db-wal"
check eq "$(rows "$db")" 10
check eq "$(sqlite3 "$db" 'PRAGMA integrity_check;')" ok
# The replaced database is kept, with its WAL.
check eq "$(rows "$(find "$w/data" -path '*before-restore-*' -name tqtr.db)")" 40
end

begin "restore is not undone by a rollback journal left next to the old database"
stub_docker_ps
db=$w/data/tqtr.db
make_db "$db" 5000
check run backup.sh
rm -f "$db"*
sqlite3 "$db" "CREATE TABLE a(v); INSERT INTO a VALUES(1);"
hold_open "$db" "PRAGMA synchronous=OFF; BEGIN; UPDATE a SET v=2;"
while [[ ! -s $db-journal ]]; do sleep 0.1; done
cp "$db-journal" "$w/journal"
release
cp "$w/journal" "$db-journal"
check run restore.sh "$(newest)"
check eq "$(sqlite3 "$db" 'PRAGMA integrity_check;')" ok
check eq "$(rows "$db")" 5000
check test -s "$(find "$w/data" -path '*before-restore-*' -name tqtr.db-journal)"
end

begin "restore does not write through links the container left in the data directory"
stub_docker_ps
make_db "$w/data/tqtr.db" 5
check run backup.sh
echo secret > "$w/shadow"
ln -s "$w/shadow" "$w/data/tqtr.db.restore"
ln -s "$w/nowhere" "$w/data/tqtr.db-journal"
check run restore.sh "$(newest)"
check eq "$(cat "$w/shadow")" secret
check not test -L "$w/data/tqtr.db-journal"
check eq "$(rows "$w/data/tqtr.db")" 5
end

begin "restore works on a new server without a database"
stub_docker_ps
make_db "$w/data/tqtr.db" 7
check run backup.sh
rm -rf "$w/data"
mkdir "$w/data"
check run restore.sh "$(newest)"
check eq "$(rows "$w/data/tqtr.db")" 7
check eq "$(ls "$w/data")" tqtr.db
end

begin "restore refuses while the server runs, without Docker, and from a damaged backup"
stub_docker_ps tqtr-server tqtr-cloudflared
make_db "$w/data/tqtr.db" 3
check run backup.sh
sqlite3 "$w/data/tqtr.db" "INSERT INTO a VALUES(4);"
check not run restore.sh "$(newest)"
stub docker <<'EOF'
exit 1
EOF
check not run restore.sh "$(newest)"
stub_docker_ps
head -c -20 "$(newest)" > "$w/truncated.db.gz"
check not run restore.sh "$w/truncated.db.gz"
: | gzip > "$w/empty.db.gz"
check not run restore.sh "$w/empty.db.gz"
check not run restore.sh "$w/missing.db.gz"
check not run restore.sh
check eq "$(rows "$w/data/tqtr.db")" 4
check eq "$(ls "$w/data")" tqtr.db
end

# --- health check -----------------------------------------------------------------------------------------

token=123456:AAtest_Token-x
health_case() {
  begin "$1"
  : > "$w/sent"
  # Quotes and CRLF are what a file edited on Windows may contain.
  printf 'TQTR_SECRET_KEY=never-read\nTELEGRAM_BOT_TOKEN="%s"\r\nOPS_TELEGRAM_CHAT_ID=-1004242\r\n' "$token" > "$w/env"
  stub docker <<'EOF'
[[ -e $CASE_DIR/no-container ]] && { echo "Error: No such object: tqtr-server" >&2; exit 1; }
[[ $1 == inspect ]] && echo "$(cat "$CASE_DIR/container" 2> /dev/null || echo running) 172.18.0.2 "
EOF
  stub curl <<'EOF'
case " $* " in
  *" http://172.18.0.2:8080/health "*) [[ ! -e $CASE_DIR/unhealthy ]] || exit 28 ;;
  *" --config - "*)
    config=$(cat)
    [[ $* == *AAtest* ]] && echo "TOKEN ON COMMAND LINE" >> "$CASE_DIR/sent"
    [[ $config == 'url = "https://api.telegram.org/bot123456:AAtest_Token-x/sendMessage"' ]] || exit 3
    [[ " $* " == *" chat_id=-1004242 "* ]] || exit 3
    [[ -e $CASE_DIR/telegram-down ]] && { echo "curl: (6) Could not resolve host" >&2; exit 6; }
    echo "${!#}" | tr '\n' ' ' >> "$CASE_DIR/sent"; echo >> "$CASE_DIR/sent" ;;
  *) exit 3 ;;
esac
EOF
}
tick() { # tick N [expected exit]: N timer runs
  local i code
  for ((i = 0; i < $1; i++)); do
    run healthcheck.sh
    code=$?
    if [[ -n ${2:-} ]]; then check eq "$code" "$2"; fi
  done
}
sent() { wc -l < "$w/sent" | tr -d ' '; }

health_case "a healthy server and a short restart send nothing"
tick 5 0
touch "$w/unhealthy"
tick 2 0
rm "$w/unhealthy"
tick 1 0
touch "$w/unhealthy"
tick 2 0
rm "$w/unhealthy"
tick 5 0
check eq "$(sent)" 0
end

health_case "a server that is down is announced once, and its recovery once"
echo exited > "$w/container"
tick 2 0
check eq "$(sent)" 0
tick 20 0
check eq "$(sent)" 1
check grep -q exited "$w/sent"
rm "$w/container"
tick 10 0
check eq "$(sent)" 2
check grep -q 복구 "$w/sent"
touch "$w/unhealthy"
tick 10 0
check eq "$(sent)" 3
check not grep -q TOKEN "$w/sent"
end

health_case "a missing container counts as down"
touch "$w/no-container"
tick 4 0
check eq "$(sent)" 1
end

health_case "an alert that Telegram did not take is retried until it is delivered"
touch "$w/unhealthy" "$w/telegram-down"
tick 2 0
tick 3 1
check eq "$(sent)" 0
rm "$w/telegram-down"
tick 5 0
check eq "$(sent)" 1
rm "$w/unhealthy"
touch "$w/telegram-down"
tick 2 1
rm "$w/telegram-down"
tick 5 0
check eq "$(sent)" 2
end

health_case "a full disk neither silences nor repeats the alerts"
mkdir "$w/disk"
ln -s /dev/full "$w/disk/state.tmp"
export STATE_DIRECTORY=$w/disk # only the tmpfs in RUNTIME_DIRECTORY takes writes
touch "$w/unhealthy"
tick 6 0
check eq "$(sent)" 1
rm "$w/unhealthy"
tick 3 0
check eq "$(sent)" 2
unset STATE_DIRECTORY
end

health_case "a damaged state file does not stop the check"
: > "$w/run/state"
tick 1 0
echo "x y" > "$w/run/state"
touch "$w/unhealthy"
tick 3 0
check eq "$(sent)" 1
end

health_case "missing settings are reported by name, even while the server is healthy"
sed -i '/OPS_TELEGRAM/d' "$w/env"
check not run healthcheck.sh
check grep -q OPS_TELEGRAM_CHAT_ID "$w/out"
printf 'TELEGRAM_BOT_TOKEN=\nOPS_TELEGRAM_CHAT_ID=1\n' > "$w/env"
check not run healthcheck.sh
check grep -q TELEGRAM_BOT_TOKEN "$w/out"
end

echo "$failed failed checks"
((failed == 0))
