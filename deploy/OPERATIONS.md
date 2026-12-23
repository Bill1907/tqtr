# 백업과 모니터링

호스트(VPS)에서 도는 것은 systemd timer 두 개뿐입니다. 상주 프로세스는 없습니다.

| timer | 주기 | 하는 일 |
|---|---|---|
| `tqtr-backup` | 매일 06:30 KST | DB 스냅샷을 `/var/backups/tqtr`에 저장, 최근 14개만 유지 |
| `tqtr-healthcheck` | 1분 | 서버가 응답하지 않으면 텔레그램으로 알림 |

토스 실시간 연결 끊김 알림은 서버 안에 들어 있어 따로 설치할 것이 없습니다([아래](#알림)).

백업과 서버 다운 감시는 따로 설치합니다. 백업은 텔레그램 없이도 돌아가니 먼저 설치하고, 감시는 봇을 만든 뒤에 추가해도 됩니다.

## 백업 설치

1. PC의 저장소 루트에서 파일을 올립니다.
   ```bash
   scp -r deploy/scripts deploy/systemd root@<VPS>:/opt/tqtr/
   ```
2. VPS에서 설치합니다. 서버를 한 번 켜서 `/opt/tqtr/data/tqtr.db`가 생긴 뒤에 합니다.
   ```bash
   sudo apt install -y sqlite3
   sudo chown -R root:root /opt/tqtr/scripts          # root로 실행되므로 root만 고칠 수 있게
   sudo cp /opt/tqtr/systemd/tqtr-backup.* /etc/systemd/system/
   sudo systemctl daemon-reload
   sudo systemctl enable --now tqtr-backup.timer
   ```
3. 바로 한 번 실행해 파일이 생기는지 봅니다.
   ```bash
   sudo systemctl start tqtr-backup.service && sudo ls -l /var/backups/tqtr
   systemctl list-timers tqtr-backup.timer
   ```
   DB는 컨테이너 사용자(10001) 권한으로 읽습니다. `/opt/tqtr`를 다른 계정이 들어갈 수 없게(`chmod 700`) 해 두었으면 실패하니 기본값 755로 둡니다.

로그는 `journalctl -u tqtr-backup`에 있습니다. **백업 실패는 알림이 오지 않으니** 가끔 `sudo ls -l /var/backups/tqtr`로 최근 날짜를 확인합니다.
보관 개수는 `sudo systemctl edit tqtr-backup.service`에서 `[Service]` 아래 `Environment=TQTR_BACKUP_KEEP=30`처럼 바꿉니다.

## 서버 다운 감시 설치 (선택)

설치하지 않으면 서버가 죽어도 알림이 없습니다. 나머지 기능은 그대로 동작합니다. 파일은 백업 설치 1번에서 올린 것을 씁니다.

1. `/opt/tqtr/.env`에 `TELEGRAM_BOT_TOKEN`(BotFather 발급)과 `OPS_TELEGRAM_CHAT_ID`를 넣습니다. 뒤의 것은 알림을 받을 채팅의 숫자 ID이고,
   웹 설정에 넣은 chat ID와 같아도 됩니다. 여럿이 받으려면 봇을 넣은 그룹의 ID(음수)를 씁니다.
   봇 토큰을 새로 넣었으면 `docker compose up -d server`로 서버에도 반영해야 체결·끊김 알림이 나갑니다.
2. VPS에서 설치합니다.
   ```bash
   sudo apt install -y curl
   sudo chown -R root:root /opt/tqtr/scripts
   sudo cp /opt/tqtr/systemd/tqtr-healthcheck.* /etc/systemd/system/
   sudo systemctl daemon-reload
   sudo systemctl start tqtr-healthcheck.service      # 설정이 빠졌으면 여기서 실패하고 이유가 로그에 남음
   sudo systemctl enable --now tqtr-healthcheck.timer
   ```
3. `docker compose stop server` 후 2~3분 기다렸다가 `docker compose start server`를 합니다. 다운과 복구 알림이 한 번씩 와야 합니다.

로그는 `journalctl -u tqtr-healthcheck`에 있습니다.

## 백업을 VPS 밖에도 두기

`/var/backups/tqtr`는 같은 디스크라 VPS가 사라지면 함께 사라집니다. PC에서 주기적으로 받아 둡니다.

```bash
scp "root@<VPS>:/var/backups/tqtr/*.db.gz" ./tqtr-backups/
```

백업에는 이메일, 토스 Client ID와 계좌 식별 번호, 텔레그램 chat ID, 주문·체결 내역이 그대로 들어 있습니다. 토스 Secret과 토큰만 `TQTR_SECRET_KEY`로
암호화되어 있습니다.

## `TQTR_SECRET_KEY` 보관

DB 백업과 키가 한곳에 있으면 암호화한 의미가 없습니다. 키는 **비밀번호 관리자**(Bitwarden, 1Password 등)에 넣고, 백업과 같은 폴더·같은 클라우드 드라이브에
두지 않습니다. 실행에 필요한 `/opt/tqtr/.env`의 사본은 그대로 둡니다.

1. 키를 만든 직후 VPS에서 출력해 비밀번호 관리자에 저장합니다.
   ```bash
   sudo sed -n 's/^TQTR_SECRET_KEY=//p' /opt/tqtr/.env
   ```
2. 저장한 값이 맞는지 지문으로 비교합니다. 두 출력이 같아야 합니다.
   ```bash
   sudo sed -n 's/^TQTR_SECRET_KEY=//p' /opt/tqtr/.env | tr -d "\"'\r\n" | sha256sum | cut -c1-12
   read -rs K; printf %s "$K" | sha256sum | cut -c1-12; unset K     # 관리자에 저장한 값을 붙여넣고 Enter
   ```

- `/opt/tqtr`를 통째로 압축해 옮기지 않습니다. `.env`와 DB가 함께 나갑니다. 백업은 `/var/backups/tqtr`만 옮깁니다.
- VPS 업체의 스냅샷·자동 백업은 디스크 전체라 키와 DB가 함께 들어 있습니다. 쓴다면 업체 계정에 2단계 인증을 켭니다.
- 키를 바꾸면 그 전 백업은 이전 키로만 풀립니다. 이전 백업이 모두 지워질 때까지(기본 14일) 이전 키도 보관합니다.
- 키를 잃어도 주문·체결·설정·작도는 복원됩니다. 새 키를 넣고 각 사용자가 설정에서 토스 Client ID/Secret을 다시 입력하면 됩니다.

## 이전 버전으로 되돌리기

TQQQ만 지원하던 서버(스키마 2 이하)로 되돌릴 때만 필요한 절차입니다. 세 종목을 지원하는 지금 서버는 DB를 스키마 3으로 올립니다. 표는 그대로지만, 그 전 서버는 버전 숫자가 자기보다 크면
`database schema is newer than this server` 오류를 내고 시작하지 않습니다. 되돌릴 때는 숫자만 2로 고칩니다. 데이터는 지우지 않습니다.

**이전 서버는 TQQQ만 압니다.** QQQ·SQQQ 주문을 보여 주지도, 킬스위치로 취소하지도 못하므로 되돌리기 전에 모두 없앱니다. 운영자는 다른 사용자의 주문을
볼 수 없으니 1번과 5번은 **사용자마다 직접** 합니다.

1. 웹에서 **킬스위치를 켜면서 "세 종목 미체결 주문 일괄 취소"를 선택**합니다. 킬스위치는 되돌린 뒤에도 켜진 채로 남아, 열려 있던 탭에서도 그사이 새 주문이
   들어오지 않습니다. 취소 실패가 있으면 미체결 목록에서 다시 취소하고, QQQ·SQQQ 주문이 남지 않았는지 봅니다. **5번까지 해제하지 않습니다.**
   - **새 서버가 뜨지 않아 웹을 쓸 수 없으면** 대신 토스 앱에서 QQQ·SQQQ 미체결 주문을 취소합니다. 서버가 꺼져 있어 이 웹으로는 새 주문이 들어오지 않습니다.
2. 새 웹이 배포되어 있으면 Cloudflare Pages에서 웹을 먼저 이전 배포로 되돌립니다. 이어서 **main도 되돌리거나(revert) Pages의 자동 배포를 끕니다.**
   main에 새 웹이 남아 있으면 다음 push 때 다시 배포되어 이전 서버와 맞지 않습니다.
3. 서버를 멈추고 백업한 뒤 버전을 고칩니다. `sqlite3`는 백업 스크립트처럼 컨테이너 사용자(10001) 권한으로 실행합니다.
   ```bash
   cd /opt/tqtr
   docker compose stop server
   sudo systemctl start tqtr-backup.service
   sudo setpriv --reuid=10001 --regid=10001 --clear-groups sqlite3 data/tqtr.db 'PRAGMA user_version = 2;'
   ```
4. `.env`의 `SERVER_IMAGE`를 이전 이미지로 바꾸고 `docker compose up -d server`를 실행합니다. GHCR에 올린 이미지에는 `sha-<커밋 앞 7자리>` 태그가 있으니
   패키지 목록에서 고릅니다. 예: `SERVER_IMAGE=ghcr.io/<owner>/tqtr-server:sha-<커밋>`
5. 사용자마다 토스 앱에서 QQQ·SQQQ 미체결 주문이 없는지 확인하고, 웹에서 킬스위치를 해제합니다.

**되돌린 뒤 QQQ·SQQQ 보유분은 이 웹에 보이지 않고 팔 수도 없습니다.** 토스 앱에서 팝니다.

나중에 새 서버를 다시 켜면 스키마 3이 다시 적용되고, 그동안 빠진 QQQ·SQQQ 기록도 전체 기간을 다시 받아 채웁니다. `data/market.db`는 이전 서버가
쓰지 않으니 그대로 두어도 됩니다. 그동안 토스 키를 바꾸거나 지운 사용자의 봉은 새 서버가 시작할 때 지웁니다.

## 복원

1. 서버를 멈춥니다. 켜져 있으면 스크립트가 거부합니다. 감시를 설치했다면 몇 분 넘게 멈출 때 다운 알림이 옵니다.
   ```bash
   cd /opt/tqtr
   docker compose stop server
   ```
2. 백업을 골라 복원합니다.
   ```bash
   sudo ls -1 /var/backups/tqtr
   sudo bash scripts/restore.sh /var/backups/tqtr/tqtr-<시각>.db.gz
   ```
   압축과 무결성을 확인한 뒤에만 교체합니다. 쓰던 DB는 `-wal`, `-journal`까지 `data/before-restore-<시각>/`으로 옮겨 둡니다.
   손으로 복원할 때도 `tqtr.db`만 덮어쓰면 안 됩니다. 남아 있는 `tqtr.db-wal`이나 `tqtr.db-journal`이 복원한 DB에 적용되어 손상됩니다.
3. 서버를 켜고 로그를 봅니다.
   ```bash
   docker compose up -d server
   docker compose logs --tail 30 server
   ```
4. 웹에서 확인합니다.
   - **킬스위치**: 백업 시점의 상태로 돌아갑니다. 그 뒤에 켰다면 꺼져 있으니 거래 전에 먼저 봅니다.
   - 사용자마다 설정 → **연결 테스트**. 백업 속 토스 토큰이 그 사이 교체되었으면 이때 새로 발급됩니다.
   - 주문·체결: 백업 이후 빈 구간은 토스 연결 직후 자동으로 다시 동기화됩니다. 토스는 주문별 누적 체결만 주므로, 그 구간에서 나뉘어 체결된
     주문은 체결 1건으로 합쳐집니다. 손익 합계는 같지만 거래 수·승률·손익비는 원래와 다를 수 있습니다.
   - 작도와 설정은 백업 시점으로 돌아갑니다.
5. 이상이 없으면 `sudo rm -r data/before-restore-<시각>`으로 정리합니다.

**새 VPS로 옮길 때**는 [README.md](README.md) 1~7단계까지 하고, `.env`의 `TQTR_SECRET_KEY`에 비밀번호 관리자에 있는 **기존 키**를 넣습니다.
백업 파일과 `scripts/`를 올린 다음 `sqlite3`를 설치하고 위 2번부터 진행합니다. 새 IP는 토스 허용 IP에 등록해야 합니다.

백업이 쓸 만한지는 서비스를 건드리지 않고 볼 수 있습니다.

```bash
d=$(mktemp -d)     # 나만 들어갈 수 있는 폴더. DB에 이메일과 주문 내역이 있음
sudo gzip -dc /var/backups/tqtr/tqtr-<시각>.db.gz > "$d/check.db"
sqlite3 "$d/check.db" "PRAGMA integrity_check; SELECT count(*) FROM fills;"
rm -r "$d"
```

## 알림

| 상황 | 받는 사람 | 언제 |
|---|---|---|
| 토스 실시간 연결 끊김 | 그 사용자(웹 설정의 chat ID) | 3분 넘게 끊기면 한 번, 연결이 60초 유지되면 복구 한 번 |
| 서버 다운(감시를 설치한 경우) | 운영자(`OPS_TELEGRAM_CHAT_ID`) | 1분 간격 확인이 3회 연속 실패하면 한 번, 다시 응답하면 한 번 |

배포로 서버가 잠깐 재시작되는 정도로는 오지 않습니다. 오래 걸리는 작업 전에는 `sudo systemctl stop tqtr-healthcheck.timer`로 끄고, 끝나면 `start`로 켭니다.

### 못 잡는 경우

- **VPS가 꺼지거나 네트워크가 끊긴 경우.** 감시 스크립트도 같은 VPS에 있어 알림을 보낼 수 없습니다. 바깥에서 봐야 합니다.
  - 권장: **Cloudflare 터널 상태 알림**. 대시보드 Notifications → Add → Tunnel → **Tunnel Health Alert**에서 이 터널과 이메일을 고릅니다.
    VPS가 꺼지면 `cloudflared` 연결도 끊겨 터널이 Down이 됩니다. 이미 쓰는 Cloudflare의 기능이고
    [모든 Zero Trust 요금제에 포함](https://developers.cloudflare.com/cloudflare-one/networks/connectors/cloudflare-tunnel/monitor-tunnels/notifications/)됩니다.
  - 텔레그램으로 받고 싶을 때: healthchecks.io 무료 요금제처럼 신호가 끊기면 알려 주는 서비스. 계정을 만들고 VPS의 `crontab -e`에 한 줄을 넣습니다.
    ```
    * * * * * curl -fsS -m 10 -o /dev/null https://hc-ping.com/<UUID>
    ```
- 터널이나 Cloudflare Access 문제. 스크립트는 컨테이너에 직접 물어보므로 서버가 정상이면 정상으로 봅니다. 위 터널 상태 알림이 터널 쪽을 보완합니다.
- 서버가 죽었다가 Docker가 바로 다시 띄운 경우. `docker inspect -f '{{.RestartCount}}' tqtr-server`로 볼 수 있습니다.
- 텔레그램 장애. 다운 알림은 발송될 때까지 1분마다 다시 시도하지만, 끊김 알림은 한 번만 시도합니다.
- 다운 알림 뒤 VPS를 재부팅한 경우. 감시 상태는 메모리(`/run`)에 있어 새로 세므로, 복구 알림이 오지 않습니다.
