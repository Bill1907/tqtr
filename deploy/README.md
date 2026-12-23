# 배포 순서

> 실제 돈이 나가는 주문을 보내는 서버를 만드는 절차입니다. 시작하기 전에 [README.md](../README.md)의 경고와 [docs/UNVERIFIED.md](../docs/UNVERIFIED.md)를
> 읽고, 토스증권 Open API 약관이 자기 용도를 허용하는지 확인하세요.

예시 주소는 웹 `tqtr.example.com`, API `tqtr-api.example.com`입니다. 자기 도메인으로 바꿔 읽습니다.

`server` 컨테이너는 호스트 포트를 외부로 열지 않고 내부 Docker 네트워크에서만 동작하며, `cloudflared`가 Cloudflare Tunnel로 아웃바운드 연결해 `https://tqtr-api.example.com` 트래픽을 `http://server:8080`으로 전달합니다.

브라우저는 API 호스트를 직접 부르지 않습니다. `https://tqtr.example.com/api/*`(Cloudflare Pages Function)가 Access 서비스 토큰을 붙여 API로 프록시합니다. 이유와 인증 흐름은 [docs/DESIGN.md](../docs/DESIGN.md) 2장을 참고합니다.

토스 Client ID/Secret은 환경 변수로 넣지 않습니다. 각 사용자가 웹 **설정** 페이지에서 입력하고, 서버는 `TQTR_SECRET_KEY`로 암호화해 SQLite에 저장합니다.

## 배포 절차

1. **서버(VPS) 준비**
   - 공인 IPv4가 있는 Linux 서버와 SSH 키 접속 설정. 토스 API에는 IPv6 레코드가 없어 IPv4가 필요합니다. 1 vCPU·1GB를 기준으로 만들었지만 부하는 재지 않았습니다.
   - 방화벽은 SSH만 허용 (80/443/8080 인바운드 오픈 불필요)
   - 서버의 공인 IPv4를 **토스증권 WTS 설정 > Open API > 허용 IP 관리**에 등록(사용자마다 자기 계정에 등록)
   - 토스 앱에서 해외 레버리지 ETP 사전교육·기본예탁금 등 TQQQ·SQQQ 거래 사전 조건 완료

2. **Docker 및 Compose 설치**
   - Docker Engine 및 Docker Compose v2 플러그인 설치

3. **Cloudflare Zero Trust 설정** (팀 도메인 예: `your-team.cloudflareaccess.com`)
   - **Networks → Tunnels**에서 터널 생성 후 `TUNNEL_TOKEN` 발급. Published application 경로를 **이 순서로** 두 개 만듭니다:
     1. `tqtr-api.example.com`, Path `^/api/stream$` → Service `http://server:8081` (실시간 SSE 전용 이벤트 루프 포트)
     2. `tqtr-api.example.com`, Path 비움 → Service `http://server:8080` (나머지 API)
     - 1번이 없으면 `/api/stream`이 8080으로 가서 `503 stream-misrouted`가 나고 화면 실시간 표시가 멈춥니다.
   - **Access → Service credentials → Service Tokens**에서 서비스 토큰 생성(Pages Function용). Client ID/Secret 보관. 토큰이 만료되면 웹의 `/api`가 모두 막히니 만료일을 적어 둡니다.
   - **Access → Applications**
     - 웹 앱 `tqtr.example.com`(Self-hosted): 정책 Allow, Include = Emails(허용할 사용자의 이메일). AUD 태그 → `CF_ACCESS_WEB_AUD`
       - Pages 커스텀 도메인은 "Enable access policy"만으로는 보호되지 않으니 Self-hosted 앱으로 직접 등록합니다.
     - API 앱 `tqtr-api.example.com`(Self-hosted): 정책 **Service Auth**, Include = 위 서비스 토큰. AUD 태그 → `CF_ACCESS_AUD`
   - 서버는 두 JWT(서비스 토큰 JWT + 프록시가 전달한 사용자 JWT)를 모두 RS256/JWKS/aud/iss/exp로 검증합니다.
   - 웹 Access 앱을 먼저 만들고 그다음에 4단계의 커스텀 도메인을 연결합니다. 순서가 바뀌면 그동안 화면이 로그인 없이 열립니다.

4. **Cloudflare Pages 설정** ([web/README.md](../web/README.md) 참고)
   1. 이 저장소를 fork하고 `web/wrangler.toml`의 `name`에 자기 Pages 프로젝트 이름, `TQTR_API_ORIGIN`에 자기 API 주소(예: `https://tqtr-api.example.com`)를 적어 커밋합니다. API 주소가 비어 있으면 `/api`가 `500 proxy-misconfigured`로 답합니다.
   2. **Workers & Pages**에서 fork한 저장소를 연결해 Pages 프로젝트를 만듭니다. 빌드 설정은 [web/README.md](../web/README.md)에 있습니다.
   3. **Settings → Variables and Secrets**에 `CF_ACCESS_CLIENT_ID`와 `CF_ACCESS_CLIENT_SECRET`을 **둘 다 Secret(Encrypt)으로** 등록합니다. 값은 3단계에서 만든 서비스 토큰입니다.
   4. **다시 배포합니다.** Secret은 등록한 뒤의 배포부터 쓰입니다. 다시 배포하지 않으면 `/api`가 계속 `500 proxy-misconfigured`입니다.
   5. **Custom domains → Set up a custom domain**에서 웹 주소(`tqtr.example.com`)를 추가합니다. DNS에 CNAME만 직접 넣으면 `522`가 납니다([Cloudflare 문서](https://developers.cloudflare.com/pages/configuration/custom-domains/)).
   - 웹은 커스텀 도메인으로만 씁니다. `<프로젝트>.pages.dev`에서는 로그인할 수 없어 `/api`가 401입니다. 이 주소는 위 Access 앱으로 보호되지 않아 화면 파일을 누구나 볼 수 있습니다. API는 사용자 JWT가 없으면 거부합니다. 화면도 막으려면 이 주소용 Access 앱을 따로 만듭니다.

5. **서버 이미지 준비**. 미리 만든 이미지는 제공하지 않습니다. 둘 중 하나를 고릅니다.
   - **GHCR**: fork한 저장소에서 Actions를 켜고 **Server Docker Build** → **Run workflow**를 `main`에서 실행합니다. 테스트를 통과하면 `ghcr.io/<owner>/tqtr-server`에 `latest`와 `sha-<커밋 앞 7자리>` 태그로 올라갑니다. push나 PR로는 올라가지 않습니다. `latest`는 실행한 커밋이 `main`의 최신일 때만 바뀝니다. 어떤 버전이 도는지 분명하도록 `sha-` 태그를 권합니다.
   - **직접 빌드**: PC에서 `docker build -t tqtr-server:local ./server` 후 `docker save tqtr-server:local | gzip | ssh root@<VPS> 'gunzip | docker load'`

6. **서버에 배포 파일 준비**
   - 서버에 작업 디렉터리 `/opt/tqtr`를 만들고 `deploy/docker-compose.yml`, `deploy/.env.example` 배치. 백업·복원·감시가 이 경로를 씁니다. 다른 경로를 쓰려면 `deploy/scripts`의 기본 경로와 `deploy/systemd`의 유닛도 고칩니다.
   - `.env` 생성 후 값 입력 (`chmod 600 .env`):
     ```bash
     cp .env.example .env
     chmod 600 .env
     openssl rand -base64 32   # → TQTR_SECRET_KEY
     ```
   - 필수:
     - `SERVER_IMAGE`: 5번에서 만든 이미지. 예: `ghcr.io/<owner>/tqtr-server:sha-<커밋 앞 7자리>`(소유자 이름은 소문자), `tqtr-server:local`
     - `TQTR_SECRET_KEY`
     - `TQTR_ALLOWED_ORIGINS`: 웹 주소의 `https://`와 호스트만, 끝에 `/` 없이. 예: `https://tqtr.example.com`. 한글 도메인은 퓨니코드(`xn--…`)로 적습니다. 실제 웹 주소와 다르면 주문·취소·킬스위치·설정 변경이 모두 `403 csrf-rejected`로 막힙니다.
     - `CF_ACCESS_TEAM_DOMAIN`, `CF_ACCESS_AUD`, `CF_ACCESS_WEB_AUD`
     - `CF_ACCESS_SERVICE_TOKEN_ID`: 서비스 토큰 Client ID. 다른 서비스 토큰은 거부
     - `TUNNEL_TOKEN`
   - 선택: `TELEGRAM_BOT_TOKEN`(BotFather 발급, 서버 공용. 사용자별 chat ID는 설정 페이지에서)
   - 권장: 웹 Access 앱 설정에서 `CF_Authorization` 쿠키 SameSite를 **Lax**로 둡니다(서버·프록시의 CSRF 검사와 별개의 추가 방어).
   - `TQTR_SECRET_KEY`를 바꾸면 저장된 토스 Secret을 복호화할 수 없어 각 사용자가 다시 입력해야 합니다. 백업해 두세요.

7. **SQLite 볼륨 디렉터리 권한 설정**
   - 컨테이너가 비루트 사용자(`uid=10001`, `gid=10001`)로 실행되므로 `./data` 소유권을 맞춥니다:
     ```bash
     mkdir -p ./data
     sudo chown 10001:10001 ./data
     ```
   - DB는 `./data/tqtr.db`(WAL 모드, `-wal`/`-shm` 파일 동반). 스키마는 서버 시작 시 자동 마이그레이션됩니다.
   - 차트 봉 캐시는 `./data/market.db`에 저절로 생깁니다(최대 약 256MB, 백업하지 않음). 서버를 멈추고 지워도 다시 받아 채웁니다.

8. **기동**
   - GHCR 패키지가 private이면 `read:packages` 권한의 PAT로 먼저 `docker login ghcr.io`
   - 이미지 풀 및 컨테이너 기동(직접 빌드한 이미지를 쓰면 `docker compose pull cloudflared`만):
     ```bash
     docker compose pull
     docker compose up -d
     ```
   - 필수 값이 비어 있으면 `docker compose`가 변수 이름을 알리고 멈춥니다. `TQTR_SECRET_KEY`와 `TQTR_ALLOWED_ORIGINS`는 형식이 틀려도 서버가 시작하지 않고 로그에 이유를 남깁니다(`docker compose logs server`).
   - `CF_ACCESS_*` 값이 틀린 것은 시작할 때 알 수 없습니다. 서버는 뜨지만 로그인한 뒤에도 `/api`가 모두 401입니다. 이때 로그의 `assertion rejected`나 `CF_ACCESS_SERVICE_TOKEN_ID` 줄을 보고 값을 확인합니다.

9. **동작 확인**
   - 컨테이너 상태 확인: `docker compose ps`
   - 서버에서 송신 IP 확인: `curl -4 https://ifconfig.me` → 토스 허용 IP와 같은지
   - 브라우저로 `https://tqtr.example.com` 로그인 → 설정에서 토스 Client ID/Secret 저장 → **연결 테스트**
   - 차트와 호가가 실시간으로 움직이는지(SSE 경로), 차트를 왼쪽으로 넘겨 이전 봉이 이어지는지
   - **소량으로** 지정가 주문 → 정정 → 취소, 킬스위치 켜고 끄기. 매번 토스 앱의 주문 내역과 비교합니다. 이 프로젝트에서 실주문으로 확인한 적이 없는 부분입니다. 정정과 체결 기록을 확인하는 방법은 [docs/UNVERIFIED.md](../docs/UNVERIFIED.md)에 있습니다.
   - 서버 로그에는 비밀값·토큰을 남기지 않지만 사용자 이메일은 남습니다. 로그를 공유할 때 지웁니다.

10. **백업 설치, (선택) 서버 다운 감시 설치**
    - [OPERATIONS.md](OPERATIONS.md): 정기 백업, 복원, `TQTR_SECRET_KEY` 보관, 다운 알림과 한계. 백업만 먼저 설치할 수 있습니다.
    - 텔레그램과 감시를 설치하지 않으면 체결·주문 거부·연결 끊김·서버 다운 알림이 없습니다.
