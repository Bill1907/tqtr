#!/usr/bin/env bash
# Tells the operator's Telegram chat once when the server stops answering and once when it is back.
# Run every minute on the host by tqtr-healthcheck.timer, so it works while the server process is dead;
# see deploy/OPERATIONS.md.
set -euo pipefail

env_file=${TQTR_ENV_FILE:-/opt/tqtr/.env}
state=${RUNTIME_DIRECTORY:-/run/tqtr-healthcheck}/state # tmpfs: a full disk must not lose the count
container=tqtr-server
alert_after=3 # consecutive failed runs; a deploy restarts the server faster than that

# Reads one key instead of sourcing the file, which also holds TQTR_SECRET_KEY and the tunnel token.
env_value() { sed -n "s/^$1=//p" "$env_file" | tail -n 1 | tr -d "\"'\r"; }

token=$(env_value TELEGRAM_BOT_TOKEN)
chat=$(env_value OPS_TELEGRAM_CHAT_ID)
[[ $token =~ ^[0-9]+:[A-Za-z0-9_-]+$ ]] || { echo "TELEGRAM_BOT_TOKEN is missing or malformed in $env_file" >&2; exit 1; }
[[ $chat =~ ^-?[0-9]+$ ]] || { echo "OPS_TELEGRAM_CHAT_ID is missing or not a number in $env_file" >&2; exit 1; }

# The URL holds the bot token, so it goes through stdin: arguments are visible in the process list.
notify() {
  printf 'url = "https://api.telegram.org/bot%s/sendMessage"' "$token" |
    curl -fsS -o /dev/null --max-time 10 --config - --data-urlencode "chat_id=$chat" --data-urlencode "text=$1"
}

# Prints why the server counts as down; prints nothing when it is healthy.
probe() {
  local info status ip
  if ! info=$(timeout 10 docker inspect \
    -f '{{.State.Status}} {{range .NetworkSettings.Networks}}{{.IPAddress}} {{end}}' "$container" 2> /dev/null); then
    echo "컨테이너가 없거나 Docker가 응답하지 않음"
    return
  fi
  read -r status ip _ <<< "$info"
  if [[ $status != running ]]; then
    echo "컨테이너 상태 $status"
  elif ! curl -fsS -o /dev/null --max-time 5 "http://$ip:8080/health" 2> /dev/null; then
    echo "/health 응답 없음"
  fi
}

fails=0 alerted=0 since=0
if [[ -f $state ]]; then
  read -r fails alerted since < "$state" || true
  [[ "$fails $alerted $since" =~ ^[0-9]+\ [01]\ [0-9]+$ ]] || fails=0 alerted=0 since=0
fi
save() {
  echo "$fails $alerted $since" > "$state.tmp"
  mv "$state.tmp" "$state"
}

reason=$(probe)
now=$(date +%s)

if [[ -z $reason ]]; then
  ((fails > 0)) || exit 0
  if ((alerted)); then
    notify "✅ tqtr 서버가 다시 응답합니다. 약 $(((now - since + 59) / 60))분 만에 복구되었습니다." || exit 1 # retried next run
  fi
  fails=0 alerted=0 since=0
  save
  exit 0
fi

if ((fails == 0)); then since=$now; fi
fails=$((fails + 1))
code=0
if ((!alerted && fails >= alert_after)); then
  if notify "🚨 tqtr 서버가 응답하지 않습니다($reason). 미체결 주문은 토스 앱에서 확인하세요."; then
    alerted=1
  else
    code=1 # not sent, so alerted stays 0 and the next run tries again
  fi
fi
save
exit "$code"
