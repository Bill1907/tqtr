# tqtr v1 설계

소수 사용자가 각자의 토스증권 계좌로 쓰는 TQQQ·QQQ·SQQQ 수동 매매 웹. 이 문서는 큰 결정(라이브러리, API 계약, 스키마)과 그 이유를 적는다.
기준 명세: 토스 `openapi.json` 1.2.32 / `asyncapi.json` 1.2.3. 토스와 Cloudflare의 동작·약관에 대한 설명은 작성 당시(2026-12) 기준이고, 실제로
확인하지 못한 것은 [UNVERIFIED.md](UNVERIFIED.md)에 모았다. 도메인은 모두 예시다(`tqtr.example.com` 웹, `tqtr-api.example.com` API).

## 1. 구성

```mermaid
flowchart LR
  B[브라우저] -->|"same-origin /api/*\nCF_Authorization 쿠키"| P["Cloudflare Pages\ntqtr.example.com\n+ Pages Function /api 프록시"]
  P -->|"서비스 토큰 헤더\n+ X-Tqtr-User-Assertion"| A["Cloudflare Access\ntqtr-api.example.com"]
  A -->|"Cf-Access-Jwt-Assertion\n(Tunnel)"| S["C++20 server\n(VPS, Docker)"]
  S -->|REST OAuth2 Bearer| T[토스증권 Open API]
  S -->|"WSS trade:us / orderbook:us / personal:order"| T
  S --> D[(SQLite WAL /data)]
  S --> G[Telegram Bot API]
```

## 2. 교차 호스트 인증: Pages Functions 프록시 (결정)

문제: Access 쿠키 `CF_Authorization`은 호스트별로 발급된다. `tqtr.example.com`의 SPA가
`tqtr-api.example.com`을 직접 부르면, API 호스트 쿠키가 없을 때 본 요청이 Access 로그인 302로 막힌다.
Eager redirect cookie가 이를 풀 수 있다고 문서에 있으나 독립 종단간 성공 사례를 찾지 못했고 2023~2025 실패 사례가 있다.

선택: **Pages Functions(`web/functions/api/[[path]].ts`)로 같은 origin 프록시 + Access 서비스 토큰**.

- 브라우저는 항상 `https://tqtr.example.com/api/...`만 부른다(React 앱의 `fetch`·`EventSource` 모두). 같은 origin이라 CORS·프리플라이트·교차 쿠키 문제가 없다.
  (서버에는 CORS 코드를 넣지 않는다. API 앱의 엣지 CORS 설정은 남겨 두어도 무해하다.)
- Function은 요청의 사용자 Access JWT(`Cf-Access-Jwt-Assertion` 헤더, 없으면 `CF_Authorization` 쿠키 값)를
  `X-Tqtr-User-Assertion` 헤더로 옮기고, `CF-Access-Client-Id`/`CF-Access-Client-Secret`(서비스 토큰)을 붙여
  `TQTR_API_ORIGIN`으로 전달한다. 쿠키 헤더는 전달하지 않는다. 응답 본문은 스트리밍 그대로 돌려준다(SSE 포함).
- API Access 앱 정책은 **Service Auth**(이 서비스 토큰). Access가 서비스 토큰 JWT를 `Cf-Access-Jwt-Assertion`으로 넣는다.
- 서비스 토큰 JWT에는 이메일이 없다. 그래서 서버는 **두 JWT를 모두 검증**한다.
  1. `Cf-Access-Jwt-Assertion`: RS256, JWKS(`https://<team>/cdn-cgi/access/certs`, `kid`로 선택), `iss=https://<team>`,
     `aud ∋ CF_ACCESS_AUD`(API 앱), `exp`/`nbf`. 실패면 401.
  2. 그 JWT에 `email`이 있으면(브라우저가 API 호스트에 직접 로그인한 경우) 그 이메일을 쓴다.
  3. 없고 `common_name`(서비스 토큰 Client ID)이 있으면: `CF_ACCESS_SERVICE_TOKEN_ID`와 일치해야 하고(비어 있으면 이 경로를 모두 거부),
     `X-Tqtr-User-Assertion`을 같은 방식으로 검증하되 `aud ∋ CF_ACCESS_WEB_AUD`(웹 앱)여야 한다. 그 `email`이 사용자 ID다.
- 효과: 서비스 토큰이 새도 서명된 사용자 JWT 없이는 다른 사용자로 행세할 수 없다. 사용자 JWT를 위조해도 서명 검증에서 막힌다.
- JWKS 캐시: 모르는 `kid`가 오면 다시 받되 30초 쿨다운(위조 토큰으로 재조회 폭주 방지). 키 회전 주기를 가정하지 않는다.
- **CSRF 방어**: Access 쿠키는 기본 SameSite=None이라, 다른 사이트의 `<form enctype="text/plain">` 자동 제출이나 형제 서브도메인의
  단순 요청이 사용자 세션으로 주문·킬스위치 해제·자격증명 교체를 할 수 있다(JSON 파서는 text/plain 본문도 받아들인다).
  그래서 GET/HEAD가 아닌 `/api` 요청은 두 곳에서 막는다.
  - Pages Function: `Origin`이 자기 origin이어야 하고(없으면 `Sec-Fetch-Site: same-origin`), `Content-Type: application/json`이어야 한다.
    OPTIONS는 405(프리플라이트에 답하지 않으므로 교차 출처 JSON 요청은 브라우저에서 막힌다). `Origin`·`Sec-Fetch-Site`는 서버로 전달.
  - 서버(`install_csrf_guard`, 인증·핸들러 전 pre-routing): `Content-Type` ≠ `application/json`이면 415, `Origin`이 있으면
    `TQTR_ALLOWED_ORIGINS`(필수, 예: `https://tqtr.example.com`)에 있어야 하고, 없을 때 `Sec-Fetch-Site`가 있으면 `same-origin`이어야 한다(403).
    기본값은 없다. 비었거나 브라우저가 보내는 형식이 아니면(`*`, `null`, 끝의 `/`, 퓨니코드로 바꾸지 않은 한글 도메인 등) 서버가 시작하지 않는다. 남의 도메인을 허용하거나, 빠뜨린 채 떠서
    주문 취소·킬스위치까지 403으로 막히는 일을 피하기 위해서다.
  - 웹 클라이언트는 본문 없는 POST/DELETE에도 `Content-Type: application/json`을 보낸다. 추가 방어로 웹 Access 앱 쿠키 SameSite=Lax 권장.
- 시계 오차 허용: `exp`/`nbf` 각각 30초.
- 이메일은 소문자로 정규화해 사용자 ID로 쓴다. 첫 인증 시 `users` 행을 자동 생성한다. `/health`만 인증 없이 열린다.

## 3. 실시간 중계: SSE (결정)

브라우저 ← 서버 방향 단방향 푸시만 필요하다(주문은 REST). SSE를 고른 이유:
- `EventSource`가 같은 origin 쿠키를 자동으로 보내고 재연결을 내장한다. Pages Function은 응답 스트림을 그대로 넘기기만 하면 된다
  (WebSocket은 Function에서 업그레이드·양방향 펌프를 따로 구현해야 한다).
- Tunnel/Access/Pages 모두 일반 HTTP 응답으로 통과한다. 15초마다 주석 하트비트(`: ping`)로 중간 프록시 유휴 타임아웃(100초)을 피한다.
- **SSE는 HTTP 워커 스레드를 쓰지 않는다.** cpp-httplib는 연결당 스레드라, 스트림이 풀(64)을 점유하면 다른 사용자의 주문 취소·킬스위치까지
  멈춘다. 그래서 `/api/stream`은 별도 포트(`SSE_PORT`, 기본 8081)의 `SseServer`가 처리한다: `poll()` 스레드 1개가 논블로킹 소켓으로
  모든 스트림을 쓰고, 인증(JWKS 조회 가능)만 보조 스레드 1개에서 한다. 터널에서 경로 `^/api/stream$`만 8081로 보낸다(deploy/README.md).
  8080으로 잘못 오면 `503 stream-misrouted`.
- 상한: 사용자당 10개, 전체 200개(초과 시 503), 미전송 버퍼 1MB 초과 시 느린 소비자 끊기.
  사용자 상한을 넘은 **새 연결은 `429 too-many-streams`로 거절**하고 기존 스트림은 건드리지 않는다. 200이 아닌 응답이면 `EventSource`가
  자동 재연결을 멈추고 웹이 지수 백오프(2초→최대 60초)로 다시 시도한다. (가장 오래된 스트림을 닫는 방식은, 정상 종료된 200 스트림이
  `retry:` 3초 뒤 재연결되므로 탭끼리 서로 밀어내는 순환과 쿼리 재조회를 만들어 쓰지 않는다.)
- 구독자 큐가 1000개로 차면 **시세(`trade`·`orderbook`)만 오래된 것부터 버린다.** 주문·체결·킬스위치·상태 이벤트는 버리지 않고, 그것만으로
  큐가 차면 연결을 닫아 브라우저가 재연결하며 상태를 다시 받게 한다.
- 인증 대기열에는 아직 열려 있는 연결만 남긴다(닫히면 작업도 지움). 그래서 길이가 전체 연결 상한을 넘지 않고, JWKS 조회가 밀린 뒤에
  이미 떠난 연결을 인증하지 않는다. `accept`가 파일 디스크립터 부족(EMFILE 등)으로 실패하면 100ms 쉬고 다시 받는다.
- **연결 중 인증 만료 반영**: 스트림을 연 assertion들의 가장 이른 `exp`(서비스 토큰 JWT·사용자 JWT)에 닫고, 그와 별개로 최대 15분마다 닫는다.
  `EventSource`가 다시 연결하면 Access 엣지와 서버가 다시 인증하므로, JWT 만료와 Access 정책 철회(세션 폐기)가 열린 탭에도 반영된다.
- 웹: 페이지가 bfcache로 복원되면(`pageshow`의 `persisted`) 스트림을 다시 열고, `pagehide` 때 상태를 `reconnecting`으로 바꾼다.
  재연결 후 첫 `open`에서 주문·체결·보유·킬스위치 쿼리를 무효화해 놓친 이벤트를 보정한다.

**스트림마다 종목을 고른다.** `GET /api/stream?symbols=QQQ`(쉼표로 여러 개)로 요청한 종목의 `trade`·`orderbook`만 보내고, 요청이 없으면 TQQQ만
보낸다. 이벤트에는 `symbol`이 들어 있지만, 종목이 하나뿐이던 때의 웹은 그것을 모르고 받은 시세를 모두 TQQQ로 그리기 때문이다. 허용 종목(9장)이
아니면 `400`. 주문·체결·킬스위치·상태 이벤트는 종목과 관계없이 모든 스트림에 보낸다(옛 웹은 이것으로 쿼리를 다시 부르기만 한다).
- 웹은 화면에 보이는 종목 하나만 구독한다. 종목을 바꾸면 새 스트림을 열고, 그것이 열릴 때까지 이전 스트림을 닫지 않아 주문·체결 이벤트가 빠지지
  않는다. 이전 종목의 시세는 도착해도 버린다. 새 스트림이 거부되면(사용자 상한 10개를 다 쓰고 있을 때 등) 이전 스트림을 닫아 자리를 비우고 다시
  시도한다. 그사이 놓친 주문·체결은 연결된 뒤 쿼리를 다시 불러 맞춘다.

토스 WS 연결은 **사용자당 1개**를 서버가 상시 유지한다(자격증명이 있으면 브라우저가 없어도). 이유: 체결 기록과 텔레그램 체결 알림이
브라우저 접속 여부와 무관해야 한다. 계정당 동시 연결 한도 2개 중 1개만 쓴다.
- 구독 선언: `[{"type":"trade:us","codes":["TQQQ","QQQ","SQQQ"]},{"type":"orderbook:us","codes":["TQQQ","QQQ","SQQQ"]},{"type":"personal:order","codes":["<accountSeq>"]}]`.
  세 종목을 늘 함께 구독하므로 화면의 종목을 바꿔도 토스 연결은 그대로다. 종목은 프레임의 `topic`(`trade:us:QQQ`)에서 읽는다.
- 텍스트 `PING` 60초 간격. 끊기면 지수 백오프 1s→2s→…→60s(+jitter). 새 연결 전 이전 연결을 닫는다.
- `PING`을 보낸 뒤 20초 동안 아무 프레임도 오지 않으면 죽은 연결로 보고 끊어 재연결한다. 반쯤 열린 TCP 연결은 몇 분씩 쓰기가 성공해 `open`으로
  보이기 때문이다. 토스는 장이 닫혀 시세가 없을 때도 `{"type":"pong"}`으로 답하므로(명세 1.2.3) 조용한 시간에 잘못 끊지 않는다.
- `auth-revoked`이거나 핸드셰이크가 `401`이면 그 토큰을 거부된 것으로 넘긴다(아직 현재 토큰일 때만 재발급, 8장). 재발급에 실패하면 다음 시도에도
  거부된 토큰으로 넘긴다. `server-shutdown`이면 재연결, `rate-limit-exceeded`면 1초 후 재선언.
- 토큰 갱신 시각(8장)이 되면 미리 재발급하고 재연결한다(만료 시 연결도 끊기므로). 바로 재연결하는 것은 60초 넘게 유지된 연결뿐이고,
  연결 직후 갱신·`auth-revoked`나 핸드셰이크 `401`이 반복되면 일반 끊김처럼 지수 백오프를 탄다(재발급 폭주 방지).
- 재연결 직후 REST로 주문을 재동기화한다(끊긴 구간 주문 이벤트는 재전송되지 않음).
- 사용자 A의 이벤트는 A의 SSE 구독자에게만 간다(`EventHub`가 사용자별 구독자 집합을 따로 가진다).

## 4. 서버 라이브러리 (결정)

| 용도 | 선택 | 이유 |
|---|---|---|
| HTTP 서버/클라이언트 | cpp-httplib v0.18.6 + OpenSSL | 스캐폴딩이 이미 사용. 헤더 하나, HTTPS 클라이언트 포함. SSE는 chunked provider로 충분 |
| WebSocket 클라이언트 | IXWebSocket v11.4.5 (OpenSSL, zlib 끔) | Boost 의존 없이 TLS WS 클라이언트. 재연결 루프는 직접 관리(토큰 교체 때문) |
| JSON | nlohmann/json v3.11.3 | 스캐폴딩 유지 |
| DB | SQLite3(시스템) | 스캐폴딩 유지. WAL |
| 암호 | OpenSSL 3 (EVP) | RS256 검증, AES-256-GCM, 난수. 이미 TLS 때문에 링크됨 |
| 테스트 | 자체 최소 하니스 + ctest | 외부 테스트 프레임워크 의존·네트워크 실패 지점을 늘리지 않음 |

빌드는 CI(GitHub Actions)나 PC에서 하고 VPS는 이미지 pull만 한다(작은 VPS에서 컴파일하지 않는다). Dockerfile 빌드 단계에서 `ctest`가 실패하면 이미지 빌드가 깨진다.

## 5. 웹 스택 (결정)

- **Vite + React 19 + TypeScript**, 패키지 매니저 **pnpm**(`pnpm-lock.yaml` 커밋, CI는 `pnpm install --frozen-lockfile`).
- **TanStack Query v5**: 서버 상태(설정, 자격증명 상태, 주문 목록, 보유, 통계, 체결, 작도). 변경(mutation) 후 관련 키 무효화.
- **TanStack Form v1**: 주문 패널, 자격증명·텔레그램·설정 폼(필드 검증 포함).
- **TanStack Router**: `/trade`(매매), `/dashboard`, `/settings` 3페이지. **코드 기반 라우트 트리**를 쓴다. 파일 기반은 라우터 플러그인이
  빌드 중 `routeTree.gen.ts`를 생성하는데, `tsc --noEmit`이 빌드보다 먼저 돌아 생성 파일 커밋·순서 관리가 필요하다. 3페이지라 이득이 없다.
  Pages `_redirects`(`/* /index.html 200`)로 히스토리 라우팅 새로고침을 처리한다.
- **스타일링: 전역 CSS 한 장 + CSS 변수(다크 테마), UI 컴포넌트 라이브러리 없음.** 이유: 화면이 호가창·주문 패널·표 위주의
  밀집 레이아웃이라 범용 컴포넌트 이득이 작고, 필요한 상호작용은 버튼·입력·표·모달(네이티브 `<dialog>`)뿐이다.
  의존성과 번들을 늘리지 않고(소수 사용자, 유지보수 1명) 빌드 설정(Tailwind/PostCSS 등)도 늘리지 않는다.
- **실시간 데이터: Query 캐시가 아닌 별도 스토어**(`useSyncExternalStore`). 이유: 체결·호가는 초당 여러 번 오고 LOSSY라 최신값만 의미가 있다.
  Query 캐시에 넣으면 매 틱마다 구조적 공유·옵저버 알림이 돌고 캐시 수명(gc, refetch) 규칙과 맞지 않는다. 스토어는 최신 호가·최근 체결 N건만
  보관하고 컴포넌트 갱신은 `requestAnimationFrame`으로 묶는다. 차트는 스토어를 구독해 명령형으로 갱신한다.
  반면 드물고 정합성이 중요한 `order`·`fill`·`killswitch` 이벤트는 해당 Query 키(`orders`, `fills`, `holdings`, `buying-power`, `stats`, `me`)를
  **무효화**해 서버 값으로 다시 맞춘다.
- **차트: KLineChart v10(`klinecharts` 10.1.1, Apache-2.0)**. 이유:
  - TradingView Advanced Charts는 라이선스가 개인·비공개(로그인 뒤) 용도를 허용하지 않는다고 판단했다.
  - Lightweight Charts는 작도·지표·직렬화가 없다.
  - KLineChart는 추세선(segment/rayLine/straightLine)·수평선·수직선·평행 채널·priceLine·fibonacciLine·brush·annotation overlay와
    MA·VOL 지표가 내장이고, 작도 좌표가 timestamp 기준이라 주기를 바꿔도 유지된다. gzip 약 59KB로 Lightweight Charts와 비슷하다.
- **`web/src/chart/` 모듈만 `klinecharts`를 import한다.** 나머지 코드는 `ChartAdapter` 인터페이스(캔들 설정/갱신, 체결 마커,
  작도 도구 선택, 작도 직렬화/복원, 지표)만 쓴다. React 쪽은 `<CandleChart>`가 어댑터를 `useEffect`에서 만들고 정리한다.
- 데이터 공급: `setSymbol`/`setPeriod`/`setDataLoader({getBars, subscribeBar})`. 5m/1h 봉은 서버가 1m 봉을 모아 만든다(8장). 실시간 체결가는
  `subscribeBar` 콜백으로 마지막 봉을 갱신하거나(같은 timestamp) 새 봉을 추가한다.
- **과거 봉**: 왼쪽 끝이 보이면 라이브러리가 `getBars({type:'forward'})`로 이전 봉을 요청하고, 웹은 `before=<가장 오래된 봉>`으로 그 앞의 봉을 받아
  붙인다. 콜백을 부르기 전에는 다시 요청하지 않으므로 빠르게 넘겨도 요청은 한 번에 하나다.
  - 실패하면 봉과 위치를 그대로 두고 "다시 시도"를 보여 준다. 누르면 같은 구간을 다시 받는다. 서버가 `more:false`를 주면 멈추고 "가장 오래된 봉까지
    불러왔습니다."를 잠깐 보여 준다. 첫 응답부터 `more:false`면 이전 봉을 요청할 일이 없으므로, 사용자가 왼쪽 끝까지 넘겼을 때 보여 준다.
  - 응답의 `revision`이 처음 받은 것과 다르면 그 사이 수정주가가 바뀐 것이라 이어 붙일 수 없다. 전부 다시 받고, 두 번 해도 다르면 멈추고 묻는다.
  - 작도는 timestamp로, 마커는 체결 시각으로 위치를 잡아 봉이 앞에 붙어도 그대로다. 작도를 끌고 있는 동안 도착한 봉은 손을 뗀 뒤 붙인다
    (라이브러리가 끄는 거리를 봉 순번으로 잰다).
  - 주기를 바꾸면 보던 시각을 찾아간다. 네 번까지만 더 받아 보고, 그래도 닿지 않으면 최신 봉에서 시작한다.
  - 이전 주기의 봉이 새 주기 이름 아래 남지 않게, 0.15초 안에 응답이 없으면 차트를 비우고 "불러오는 중…"을 보여 준다. 그보다 빨리 오면 비우지 않고 바로
    바꾼다(깜빡임을 줄이려고). 새 주기의 봉을 다 받을 때까지는 체결도 차트에 그리지 않는다.
  - 봉이 없으면 라이브러리가 차트 위 위치의 시각을 구하지 못해, 그때 그리거나 끈 작도는 좌표를 잃는다. 그래서 봉이 없는 동안 작도 도구를 막고 작도를
    차트에서 떼어 둔다. 저장 문서에는 그대로 있고 봉이 오면 다시 그린다. 고른 도구는 남지만, 찍던 점은 처음부터 다시 찍는다.
- **종목 전환**: 화면의 종목은 실시간 스토어의 `symbol` 하나로 정하고 이 기기의 `localStorage`(`tqtr.symbol`)에 기억한다. 차트·호가·체결·주문
  패널은 종목을 `key`로 삼아 새로 만들기 때문에 입력하던 가격·수량, 확인창, 누르던 호가가 다른 종목으로 넘어가지 않는다.
  호가를 눌러 고른 가격에는 종목을 함께 적고, 주문 패널은 자기 종목이 아니면 무시한다. 늦게 도착한 REST 응답은 요청한 종목이 화면에 있을 때만
  쓰고, 응답의 `symbol`이 요청과 다르면 오류로 처리한다.
  - 전환 전에 보낸 주문의 결과는 전환 뒤에도 그 주문의 종목과 함께 보여 준다. 응답을 기다리는 동안에는 다음 주문을 보낼 수 없다. 주문 요청의 상태는
    매매 화면이 아니라 레이아웃이 갖고 있어, 대시보드에 갔다 와도 같다. 결과를 모르는 주문은 9장대로 따로 기억한다.
  - 미체결 주문과 킬스위치는 종목과 관계없이 늘 보인다. 체결 마커와 보유 수량은 보고 있는 종목 것이다.
- 사각형은 내장이 없어 `registerOverlay`로 `rect` overlay를 직접 등록한다(외부 extension 의존 없음).
- 체결 마커는 전용 API가 없어 매수/매도 마커용 커스텀 overlay(또는 `simpleAnnotation`)로 그린다. 저장 대상이 아니다.
- 지표: 내장 `MA`·`EMA`·`BOLL`(캔들 pane)과 `VOL`·`RSI`·`MACD`(각자 별도 pane)를 사용자가 켜고 끈다. 기본은 `MA`·`VOL`,
  계산 기간은 라이브러리 기본값이다. 켠 목록은 사용자 설정 `ui.chartIndicators`(이름 배열)에 저장한다. 키가 없으면 기본값,
  빈 배열이면 모두 끔, 모르는 이름은 무시한다.
  - 서버는 `POST /api/settings`의 `ui`를 통째로 바꾼다. 그래서 웹은 저장 직전에 `GET /api/settings`로 최신 `ui`를 읽고, 거기에 방금 누른
    켜기/끄기 하나만 적용해 보낸다(`useSaveUi`). 다른 창에서 바꾼 지표와 `ui`의 다른 키는 유지된다. 한 탭의 저장은 하나씩 순서대로 한다.
    두 창의 저장이 겹치면(한쪽의 읽기와 쓰기 사이에 다른 쪽이 쓰면) 한쪽 변경이 빠질 수 있으나 화면 설정이라 감수한다.
  - 끈 지표 pane의 작도는 지우지 않는다. pane ID를 `vol_pane`·`rsi_pane`·`macd_pane`으로 고정하고, pane이 없는 작도는 저장 문서에 그대로 두었다가
    지표를 다시 켤 때 그린다(라이브러리에 맡기면 캔들 pane으로 옮겨져 값이 틀어진다). 숨은 작도는 선택돼 있었더라도 "선택 삭제" 대상이 아니다.
    그 pane에서 그리던 미완성 작도는 완성할 수 없으므로 지표를 끌 때 버린다.
- 작도는 종목마다 따로 저장한다(`drawings` 표의 키에 처음부터 `symbol`이 있어 기존 TQQQ 작도는 그대로다). 종목을 떠날 때 마지막 작도를 바로
  저장하므로, 실패했을 때는 그 차트가 이미 없을 수 있다. 그래서 저장 실패는 화면 위쪽에 종목과 "다시 저장" 버튼으로 알리고, 저장될 때까지 어느
  화면에서나 남긴다. 그 종목으로 돌아가면 서버의 것 대신 저장하지 못한 작도를 보여 준다. "다시 저장"은 실패한 때의 것이 아니라 누를 때의 최신 작도를
  보낸다(그사이 더 그린 것을 옛 내용으로 덮지 않게).
- 작도 저장 형식(`/api/drawings`의 `data`): `{"version":2, "overlays":[{name, id, groupId, paneId, points:[{timestamp, value}],
  lock, visible, zLevel, mode, styles, extendData}]}` — `getOverlays()`에서 이 필드만 골라 저장하고 `createOverlay()`로 복원한다.
  체결 마커 등 시스템 overlay는 별도 groupId로 구분해 저장에서 뺀다. 서버는 내용을 해석하지 않는 불투명 JSON(≤256KB)으로 보관한다.
  - 점이 모자라 화면에 보일 것이 없는 작도는 저장할 때도 읽을 때도 버린다(도구마다 `DRAWING_TOOLS`의 `minPoints`). 점이 하나도 없는 작도를 복원하면
    라이브러리가 막 그리기 시작한 것으로 보고 다음 클릭을 그 작도의 점으로 가져간다. 전에 그렇게 저장된 작도는 읽을 때 빠지고, 다음에 작도를 저장할 때
    문서에서도 없어진다. 시각이나 값이 없는 축을 클릭한 경우에는 그리기를 처음부터 다시 받는다.
- 라이선스 고지: KLineChart Apache-2.0 LICENSE·NOTICE(NOTICE에 포함된 TradingView Lightweight Charts 저작권 표기 포함)와 번들에 들어가는
  React·TanStack 패키지의 MIT 고지를 `web/public/THIRD_PARTY_NOTICES.txt`로 배포하고 설정 화면에서 링크한다. 번들에 들어가는 패키지나 버전이
  바뀌면 이 파일도 고친다.

## 6. 데이터 저장 (SQLite)

- `PRAGMA journal_mode=WAL`, `foreign_keys=ON`, `busy_timeout=5000`. 파일 `DB_PATH`(기본 `/data/tqtr.db`).
- 마이그레이션: `PRAGMA user_version`으로 버전 관리. 서버 시작 시 미적용 버전을 트랜잭션 하나씩 순서대로 적용.
- 사용자 격리: `Store`의 모든 사용자 데이터 메서드는 첫 인자로 사용자 이메일을 받고 모든 SQL에 `user_email = ?`가 들어간다.
  사용자 ID 없이 사용자 데이터를 읽는 메서드는 없다(예외: 서버 시작 시 WS를 띄울 사용자 목록 `users_with_credentials()`).
- 암호문은 AAD에 용도와 이메일(`secret:<email>`, `token:<email>`)을 넣어, DB에서 행을 다른 사용자로 옮기면 복호화가 실패한다.

스키마 v1:

```sql
users(email PK, created_at)
credentials(user_email PK→users, client_id, client_secret_enc, account_seq, access_token_enc, token_expires_at, updated_at)
settings(user_email PK→users, confirm_orders DEFAULT 1, telegram_chat_id, kill_switch DEFAULT 0, kill_switch_at, last_sync_at, ui_json)
orders(user_email→users, order_id, client_order_id, symbol, side, order_type, status, price, quantity,
       filled_quantity, average_filled_price, ordered_at, updated_at, PK(user_email, order_id))
fills(id PK, user_email→users, order_id, symbol, side, cum_quantity_micro, quantity, amount, price, commission, tax,
      filled_at, source, UNIQUE(user_email, order_id, cum_quantity_micro))
drawings(user_email→users, symbol, data, updated_at, PK(user_email, symbol))
```

스키마 v2(추가만):

```sql
order_replacements(user_email→users, order_id, replaces_order_id, requested_at, first_quantity, carries_fills DEFAULT 0,
                   PK(user_email, order_id))   -- 정정으로 새로 받은 주문 ID → 원주문 ID. first_quantity: 사슬 첫 주문의 수량
```

v2로 올릴 때 `settings.last_sync_at`과 `credentials.account_seq`를 비운다. v1이 나중에 확정된 비용 없이 적은 체결과 검증하지 않고 고른 계좌를
다음 동기화에서 다시 받기 위해서다(기록은 멱등이라 중복되지 않는다).

스키마 v3은 표를 바꾸지 않고 `settings.last_sync_at`만 비운다. v2까지는 TQQQ만 동기화했으므로 QQQ·SQQQ는 처음 한 번 전체 기간을 받아야 하기
때문이다. TQQQ도 다시 받지만 중복 기록되지 않는다. 버전을 올린 이유는 이 일을 정확히 한 번 하기 위해서다. 옛 서버는 자기보다 새 버전의 DB로는
시작하지 않으므로 되돌릴 때 `user_version`을 2로 고친다(`deploy/OPERATIONS.md`). 다시 v3으로 올리면 그동안 빠진 QQQ·SQQQ 기록도 다시 받는다.

시각은 모두 epoch 밀리초 정수.

받은 봉은 이 DB가 아니라 `MARKET_DB_PATH`(기본: `DB_PATH`와 같은 폴더의 `market.db`)에 둔다(8장). 매일 백업하는 파일이 커지지 않고, 지워도
토스에서 다시 받을 수 있다.

### 체결 기록과 중복 방지

토스는 건별 체결 REST가 없고 주문의 `execution`(누적 체결 수량·금액·수수료·세금)만 준다. WS `personal:order`도 주문 스냅샷이다.
그래서 주문 스냅샷을 받을 때마다 **누적 체결 수량이 늘어난 만큼을 체결 1건**으로 기록한다.
- 증분 수량 = 새 누적 수량 − 기록된 누적 수량, 증분 금액 = 새 누적 금액 − 기록된 누적 금액, 증분 단가 = 증분 금액 / 증분 수량.
- 중복 키 `(user_email, order_id, cum_quantity_micro)`(누적 수량 × 10⁶ 정수). WS와 REST 동기화가 같은 상태를 두 번 보내도 한 건만 남는다.
- **누적 수량이 같은 스냅샷은 보정에 쓴다.** 정확한 `filledAmount`, 나중에 확정된 수수료·세금과의 차액을 그 주문의 최근 체결부터 반영한다
  (체결 한 건의 비용은 0 밑으로 내리지 않음). 값이 없거나 0이면 아직 모르는 것으로 보고 기존 값을 지우지 않는다. 비용을 낮추는 보정은
  REST 스냅샷만 한다(WS는 늦게 도착할 수 있음).
- **체결 시각**: WS 스냅샷에는 `execution.filledAt`이 없어 수신 시각으로 적고, REST가 `filledAt`(그 주문의 마지막 체결 시각)을 주면
  마지막 체결을 그 시각으로 바꾸고 앞선 체결도 그보다 늦지 않게 맞춘다. 두 출처가 섞여 빠른 왕복 매매의 순서가 뒤집히지 않게 하기 위해서다.
  REST 주문은 주문 시각 순으로 기록해, 같은 초에 체결된 건은 주문 순서대로 재생된다.
- REST 동기화: 종목마다 `GET /api/v1/orders?status=CLOSED&symbol=<종목>&limit=100`을 커서로 끝까지(첫 동기화는 `from` 없이 전체 기간, 이후 마지막 동기화일
  −7일부터: 결제 때 확정되는 비용을 다시 받기 위해), 그리고 `status=OPEN`(부분 체결분). 목록이 중간에 끊기면(`hasNext`인데 커서 없음)
  받은 것은 기록하되 오류를 내고 마지막 동기화 시각을 바꾸지 않는다. 한 종목이 실패해도 나머지 종목은 받아서 기록한다. 시각은 세 종목이 모두
  끝까지 왔을 때만 바꾼다. 종목의 첫 동기화 결과가 매도로 시작하면 경고 로그를 남긴다.
  CLOSED를 종목별로 나눠 받는 이유는 계좌에 다른 종목의 기록이 얼마나 있을지 모르기 때문이다. OPEN은 나뉘지 않는 한 번의 응답이라(명세) 종목
  없이 받아 거른다.
- **정정 주문**: 정정하면 새 주문 ID가 생긴다. 토스가 새 주문의 `execution`에 원주문 체결분을 포함하는지는 문서에 없다. 그래서
  `order_replacements`에 연결을 적어 두고, 다음 중 하나로 **증명될 때만** 원주문 체결분으로 보고 한 번만 센다.
  - 앞선 주문 하나(A)의 기록 + 새 주문의 누적 > 사슬 첫 주문의 수량. 미국 주식은 정정으로 수량을 바꿀 수 없으므로(명세), 여러 번 정정해도 체결
    합계가 처음 주문한 수량을 넘을 수 없다. A 다음부터 새 주문까지의 정정에 적용한다. 정정 직후 나머지가 모두 체결된 경우가 여기에 걸린다.
  - 새 주문의 누적 수량이 바로 앞 주문의 기록과 같고 `filledAt`이 정정 요청보다 5초 넘게 이르다. 새 주문이 생기기 전의 체결이다. 그 정정
    하나에만 적용한다.

  증명은 그것이 가리키는 정정에만 적용하고 더 앞의 정정으로 넓히지 않는다. 거부된 정정의 기록(`REPLACE_REJECTED`)이 원주문의 체결분을 보여 주는
  경우, 넓혀 적용하면 앞 주문의 진짜 체결이 지워지기 때문이다. 이미 따로 기록한 체결에서는 겹친 수량·금액만 뺀다.
  증명할 수 없으면 새 체결로 기록하고 경고 로그를 남긴다. 이중으로 남는 것보다 진짜 체결을 잃는 것이 더 나쁘다.
- TQQQ, QQQ, SQQQ 주문만 저장한다. 중복 키와 정정 사슬은 주문 ID로 묶이므로 종목이 늘어도 그대로다(정정은 종목을 바꾸지 않는다).

## 7. 손익 계산 (이동평균단가, 매도 체결마다 1건)

**종목마다 그 종목의 체결만** 시간순으로 재생한다. 평균단가·보유·실현손익이 종목 사이에 섞이지 않는다.
- 매수: `평균단가 = (평균단가×보유 + 체결가×수량) / (보유+수량)`. 매수 수수료·세금은 주당 매수비용(`feePerShare`)으로 따로 이동평균한다.
- 매도: 대응 수량 `m = min(수량, 보유)`. `실현손익 = m×(체결가−평균단가) − m×feePerShare − 매도 수수료·세금×(m/수량)`. 보유 감소, 평균단가 유지.
  보유 0이 되면 평균단가 초기화. 기록 이전 보유분 때문에 `수량 > 보유`인 부분은 원가를 모르므로 손익에서 빼고 `unmatchedSellQuantity`로 표시한다.
- 매도 체결 1건 = 거래 1건. 승: 손익>0, 패: 손익<0. 승률 = 승/전체. 손익비 = 평균 이익 / |평균 손실|.
- 일별·월별은 체결 시각의 KST 날짜 기준. 손익 곡선은 매도 체결마다 누적 실현손익.
- **기간별 집계**(`periods`): 매도 체결 시각이 시작 시각 이후(같은 시각 포함)인 거래만 센다. 시작은 KST 오늘 기준 7일 전(`1w`)·1개월 전(`1m`)·
  3개월 전(`3m`) 같은 날짜와 올해 1월 1일(`ytd`)의 00:00 KST, 전체(`all`)는 없음. 그 달에 없는 날짜면 말일로 맞춘다(3월 31일의 1개월 전 = 2월 말일).
  평균단가와 평균 매수 시각은 기간과 무관하게 전체 체결을 재생한 값이다.
- **최대 낙폭**: 기간의 누적 실현손익 곡선이 그때까지의 최고점에서 가장 크게 내려간 금액(USD). 곡선은 기간 시작에 0에서 출발하므로 첫 거래부터
  손실이면 그것도 낙폭이다. 거래가 없으면 없음, 내려간 적이 없으면 0. 보유 중 평가손익은 과거 시세를 저장하지 않아 넣지 않고,
  비율(%)은 기준이 될 투입 자본을 기록하지 않아 내지 않는다.
- **평균 보유 시간**: 이동평균단가에서는 어느 매수분을 팔았는지 구분하지 않으므로 매수 시각도 단가와 같은 방식으로 평균한다.
  매수 때 `평균 매수 시각 = (평균 매수 시각×보유 + 체결 시각×수량) / (보유+수량)`, 매도 때는 유지, 보유 0이면 초기화.
  거래의 보유 시간 = 매도 체결 시각 − 평균 매수 시각. 기간 평균은 대응 수량 `m`으로 가중한다. 장이 닫힌 시간도 포함한 달력 시간이다.
  (보유가 0이 된 시점의 `Σ m×보유 시간`은 보유 수량을 시간으로 적분한 값이라, 어느 매수분부터 팔았다고 보든 합이 같다.)
- **세 종목 합계**(`symbol=ALL`): 종목별로 계산한 거래를 매도 시각 순으로 합친 것이다.
  - 거래 수·승률·실현손익·평균 이익과 손실·일별·월별·손익 곡선은 합친 거래로 같은 식을 쓴다.
  - 최대 낙폭은 합친 누적 실현손익 곡선에서 잰다. 한 종목의 손실을 다른 종목의 이익이 메우므로 종목별 최대 낙폭의 합과 다르고 보통 그보다 작다.
  - 평균 보유 시간은 종목별 평균(위의 수량 가중)을 **매도한 주식의 매수금액**으로 가중평균한다. 1주의 값이 종목마다 수십 배 달라 수량으로 합치면
    싼 종목이 결과를 정해 버리기 때문이다. 한 종목만 거래했으면 그 종목의 값과 같다.
  - 보유는 합칠 수 없어 종목별 목록(`positions`)으로 준다.
- 통화는 USD. 환율·양도세는 반영하지 않는다. 화면에 "세무용이 아님"을 표기한다.
- 현재 보유·평가손익은 토스 `GET /api/v1/holdings` 실시간 값(토스 계산)을 종목별로 보여준다.

## 8. 토스 연동

- 자격증명: 설정 페이지에서 사용자별 Client ID/Secret 입력. Secret은 AES-256-GCM(키 `TQTR_SECRET_KEY`, 32바이트 base64, 12바이트 랜덤 IV,
  16바이트 태그, 저장 형식 `base64(iv‖ciphertext‖tag)`)으로 암호화해 저장. 응답에는 `configured`와 마스킹된 Client ID만 나간다.
  Secret은 어떤 응답·로그에도 나가지 않는다.
- 토큰: `POST /oauth2/token`(client_credentials). `expires_in`을 읽어 만료 5분 전(수명이 10분보다 짧으면 수명의 절반이 지났을 때) 재발급.
  토큰도 암호화해 DB에 보관(재시작 시 재발급 회피).
  REST가 `401 expired-token|token-revoked|invalid-token`이면 1회 재발급 후 재시도. client당 유효 토큰 1개라 재발급이 곧 다른 호출(REST·WS)의
  토큰 무효화이므로, 사용자별 뮤텍스로 직렬화하고 **거부된 토큰이 아직 현재 토큰일 때만** 재발급한다(동시 호출·WS가 서로의 새 토큰을 연쇄 무효화하지 않게).
  설정의 "연결 테스트"는 재발급을 강제하지 않고 현재 토큰으로 `GET /api/v1/accounts`를 한 번 호출해 자격증명·허용 IP를 확인한다.
- 계좌: `GET /api/v1/accounts`에서 `BROKERAGE` 계좌의 `accountSeq`를 저장해 `X-Tossinvest-Account`로 쓴다. 없으면 `account-not-found`
  (다른 유형의 계좌로 대신하지 않는다).
- 자격증명 교체: 토큰·계좌는 **그것을 얻을 때 쓴 Secret이 아직 저장돼 있을 때만** 저장한다(저장된 암호문으로 비교, 저장할 때마다 IV가 달라 유일).
  교체 전 자격증명으로 만든 클라이언트는 토큰을 새로 발급하지 않고 `409 credentials-changed`를 낸다. 다른 계정으로 바꾼 뒤 옛 계정의 토큰·계좌로
  주문이 나가는 일을 막는다.
- 호출 제한: 사용자(=client)×그룹 토큰 버킷. ORDER 10/s, ORDER_INFO 6/s(09:00~09:10 KST 3/s), ORDER_HISTORY 5/s, ASSET 5/s,
  ACCOUNT 1/s, MARKET_DATA 15/s, MARKET_DATA_CHART 20/s, AUTH 5/s. 버킷이 비면 최대 2초 기다리고, 그래도 없으면 `rate-limited`로 거부.
  토스 429는 `Retry-After`를 메시지에 담아 그대로 사용자에게 알린다(주문은 자동 재시도하지 않는다).
- 주문 멱등: 서버가 `clientOrderId`(UUIDv4)를 만든다. 웹이 재시도용으로 보낸 값(≤36자, `[A-Za-z0-9_-]`)이 있으면 그것을 쓴다. 토스는 같은 값으로
  다시 보낸 주문에 처음 결과를 돌려주지만 **10분 동안만** 그렇고, 그 뒤에는 새 주문으로 처리한다(명세). 다시 보내는 규칙은 9장.
- 오류: 토스 `code`를 한국어 안내문으로 바꿔 `{"error":{"code","message"}}`로 돌려준다(예: `prerequisite-required` → 앱에서 레버리지 ETF 사전 요건 완료 안내).

### 과거 봉과 캐시

토스는 `GET /api/v1/candles`로 1m·1d만, 한 번에 최대 200개를 `before`(그 시각 포함)부터 거꾸로 준다. 1시간봉 한 화면에 수십 번을 불러야 하므로
`CandleHistory`가 받은 봉을 `CandleCache`(SQLite `market.db`)에 저장해 다시 쓰고, 5m·1h 봉도 서버에서 만든다.

- **사용자끼리 나눠 쓰지 않는다.** 토스 약관(작성 당시 제5조③)은 시세를 본인의 매매에만 쓰게 하고 제3자 제공을 금지한다. 한 사용자의 키로 받은 봉을 다른
  사용자에게 보여 주면 여기에 걸릴 수 있어, 봉·구간·`revision`·비교 시각을 모두 사용자별로 둔다. 같은 봉을 사용자 수만큼 받고 저장하는 대신 이
  문제를 없앤다.
  - 봉은 그것을 받은 **자격증명**에도 묶인다(`owners`의 저장 시각). 자격증명이 없으면 저장된 봉이 있어도 `409 credentials-missing`이다. 바꾸거나
    지우면 그 사용자의 봉을 모두 지우고, 그때 진행 중이던 요청이 옛 자격증명으로 받은 봉도 저장하지 않는다. 지우기에 실패했거나 이 파일을 모르는
    서버가 켜진 동안 바뀌었으면 다음에 시작할 때 지운다.
- **확정된 봉만 저장한다.** 1m은 끝나고 10분, 1d는 거래일이 끝나고 하루가 지나야 저장한다. 늦게 집계된 체결과 공식 종가 때문이다. 그 전의 봉은
  받을 때마다 토스 값을 그대로 돌려준다.
- **받은 구간을 따로 적는다**(`runs`). 토스가 빈틈없이 돌려준 `[시작, 끝)`만 적고, 같은 봉이 겹치는 구간만 합친다. 구간 안에 봉이 없는 분은 거래가
  없던 것이고, 구간 밖은 아직 받지 않은 것이다. 봉의 간격을 보고 추측하지 않는다.
- **수정주가 변경**: 분할·배당이 있으면 과거 값이 통째로 바뀐다. 이전 봉을 이어 받을 때 이미 아는 봉 하나를 겹쳐 받아 비교하고, 저장된 봉을 쓸 때도
  한 시간이 지났으면 그 구간의 가장 오래된 쪽을 다시 받아 비교한다. 수정은 그 날짜 이전 전체에 걸리므로 가장 오래된 봉이 모든 변경을 드러낸다.
  가격이 하나라도 다르면 그 사용자의 그 종목 1m·1d를 모두 버리고 `revision`을 올린 뒤 다시 받는다. 거래량만 다르면 그 봉만 고친다.
  봉을 읽을 때도 `revision`을 확인해, 모으는 사이 다른 요청이 변경을 찾았으면 처음부터 다시 모은다.
- **덜 모인 봉은 보내지 않는다.** 5m·1h의 가장 오래된 봉은 그 안의 1분봉을 다 받았을 때만 보낸다. 다음 요청이 그 봉부터 이어 받으므로 빠지거나
  겹치는 봉이 없다.
- **캐시는 없어도 된다.** 열 수 없으면 로그만 남기고 토스에서 바로 받는다. 손상된 파일은 새로 만들고, 다른 용도의 SQLite 파일이면 건드리지 않는다.
  - 쓰기에 실패하면 그 요청을 캐시 없이 처음부터 다시 모으고, 쓰기가 다시 될 때까지 그 종목은 캐시에서 읽지 않는다. 지웠어야 할 봉이 남아 있을 수
    있어서다. 그동안의 `revision`도 새 값이라 이미 그려진 차트와 섞이지 않는다.
  - 주문·체결 DB와 연결을 공유하지 않는다. 저장하기 직전에 자격증명을 한 번 읽지만, 주문 쪽이 캐시를 기다리는 일은 없다.
- **용량**: 상한은 사용자와 관계없이 파일 전체에 256MB다(1m 봉 약 250만 개. 정규장·시간외를 합쳐 한 종목이 1년에 약 24만 개). 90%를 넘으면 80%까지
  줄이는데, **가장 긴 종목부터** 오래된 1m 봉을 지운다. 한 사용자나 한 종목이 다른 것을 밀어내지 않는다. 지운 구간은 "받지 않음"으로 돌아가
  필요하면 다시 받는다. 1d는 1년에 약 250개라 지우지 않는다.
- **주문을 막지 않게**: 한 요청은 토스를 최대 10번, 8초까지만 부르고 그때까지 모은 만큼 돌려준다(`more:true`이므로 웹이 이어서 요청한다).
  동시에 4개까지 처리하고 12개까지 5초 기다리며, 넘치면 `503 busy`다. HTTP 스레드 64개 중 많아야 16개만 쓰므로 주문·취소·킬스위치의 자리가 남는다.
  토큰 발급을 기다리는 시간도 이 안에서 센다(자격증명 확인을 자리를 얻은 뒤에 한다).
  호출 제한도 `MARKET_DATA_CHART`만 쓰고 ORDER와 버킷이 다르다.

## 9. 주문 규칙 (risk)

- 허용 종목은 `TQQQ`, `QQQ`, `SQQQ` 셋(`market/symbols.h`, 대소문자 무시). 시세·작도·주문·동기화·킬스위치가 모두 이 목록을 쓴다. 그 외는
  `400 symbol-not-allowed`.
- **주문은 `symbol`을 반드시 적는다.** 없으면 추측하지 않고 `400 bad-request`로 거부한다. 다른 요청은 `symbol`이 없으면 TQQQ로 보지만(11장), 주문을
  잘못 추측하면 돈이 걸리기 때문이다. 웹은 화면에 보이는 종목을 보내고 주문 버튼과 확인창에 크게 표시한다.
- **결과를 모르는 주문**: 응답이 끊기거나 5xx면 토스가 접수했을 수 있다. 웹은 그 주문의 내용과 `clientOrderId`를 화면과 따로 기억한다(`lib/sentOrders.ts`,
  이 탭의 `sessionStorage`). 종목을 바꾸거나 다른 화면에 갔다 오거나 새로고침해도 남는다.
  - 어느 종목을 보든 주문 패널 아래에 종목·내용과 "미체결 주문과 체결을 확인하라"는 안내를 보여 준다. 사용자가 "확인했음"을 누르거나 같은 주문이
    접수되면 사라진다. 다시 보낸 요청의 응답을 기다리는 중에 "확인했음"을 눌러도 기록은 남겨 두고, 그 응답까지 끊기면 다시 알린다.
  - 같은 내용(종목·방향·유형·수량·가격. `50`과 `50.00`은 같음)을 다시 보내면 **처음과 같은 ID**로 나간다. 토스가 이미 접수했으면 그 결과가 온다.
  - 토스가 ID를 기억하는 10분(여유를 두어 9분)이 지나면 같은 ID라도 새 주문이 되어 두 번 접수될 수 있다. 그때는 확인창을 꺼 둔 사용자에게도 확인창을
    띄워 경고한다. 시간은 **처음 보낸 때**부터 세고, 다시 보낸 것이 거부되거나 또 끊겨도 바꾸지 않는다. 첫 주문이 접수됐는지는 여전히 모르기 때문이다.
  - 9분이 지난 뒤 보낸 것이 접수되면 첫 주문과는 다른 주문일 수 있다. 그래서 첫 주문의 안내를 남기고, 그다음 같은 내용은 새 ID로 보낸다.
  - 접수되지 않은 것이 분명한 실패(4xx 거부, 킬스위치, 허용 IP·인증 오류)는 "접수되지 않았습니다"로 구분하고, 다음 시도는 새 ID로 보낸다. 다만 결과를
    모르는 주문을 다시 보냈다가 거부되면 첫 주문은 여전히 모르는 것이므로 안내를 남긴다.
- `side` BUY/SELL, `orderType` LIMIT/MARKET. `timeInForce`는 DAY 고정.
- 수량: 양수. 정수만 허용, 단 MARKET SELL은 소수 허용(토스 규칙). 상한 100,000주.
- 가격: LIMIT 필수·양수, $1 이상 소수 2자리, $1 미만 소수 4자리까지(토스 미국 호가 단위). MARKET이면 가격을 보내면 거부.
- 정정은 가격만(미국 규칙). 취소는 orderId로. 정정·취소 대상은 **그 사용자의 허용 종목 주문**이어야 한다. 요청에 종목을 받지 않고 저장된 주문의
  종목으로 판단한다(없으면 OPEN 목록을 다시 받아 확인). 토스 앱에서 낸 다른 종목 주문 ID는 `404 not-found`로 거부한다.
- **킬스위치**(사용자별): 켜면 세 종목의 신규 주문을 모두 `423 kill-switch-active`로 거부한다. 정정·취소는 허용(포지션 축소·정리 수단 유지).
  켤 때 `cancelOpenOrders=true`면 세 종목의 미체결 주문을 모두 취소하고 결과(성공/실패 목록, 주문마다 종목 표시)를 돌려준다. 켜고 끌 때 텔레그램 알림.
  - OPEN·CLOSED 목록은 종목 없이 한 번에 받아 거른다. 종목마다 나눠 부르면 호출이 세 배가 되고, 한 종목의 목록 실패를 따로 다뤄야 한다. 한 주문의
    취소가 거부돼도 나머지 주문의 취소는 계속한다. 허용 종목이 아닌 주문은 건드리지 않는다.
  - **켜는 순간부터 신규 주문이 막힌다.** 스위치 저장과 SSE 알림을 먼저 하고, 그다음 앞서 시작한 주문·정정이 토스 응답을 받을 때까지 기다린 뒤
    일괄 취소한다. 주문은 잠금을 얻기 전과 얻은 뒤에 스위치를 확인하므로 일괄 취소 중에도 바로 거부된다.
  - 잠금(사용자별): 주문은 스위치 확인부터 토스 접수까지, 정정은 대상 확인부터 새 주문 ID 기록까지 `order_gate`를 공유로, 일괄 취소는 배타로 쥔다.
    그래서 켜기 전에 시작된 주문·정정은 모두 일괄 취소 대상에 잡힌다. 스위치 변경 순서는 `switch_mu`로 정하는데, 저장·알림 동안만 쥐고
    `order_gate`를 기다리는 동안에는 쥐지 않으므로 교착이 없다.
  - 켠 뒤에 들어온 정정은 일괄 취소가 끝난 다음 처리한다(공유 잠금이 배타 잠금을 앞질러 킬스위치를 늦추지 않게). 끄기도 일괄 취소가 끝난 뒤
    적용한다. 끄기가 기다리는 동안 다시 켜면 나중에 켠 쪽이 이긴다.
  - 일괄 취소는 모든 대상의 최종 상태를 알 때까지 **목록 조회 → 취소**를 되풀이한다. 남은 것이 있으면 250ms, 500ms, 1s, 2s 뒤 다시 하고,
    반복은 최대 4번(30초가 지나면 새로 시작하지 않음)이다. `PENDING_CANCEL`은 다시 취소하지 않고 확정되기를 기다린다.
  - **횟수·시간 제한과 관계없이 아는 주문마다 취소를 한 번은 보낸다.** 대상은 OPEN 목록과, 목록에 아직 안 보일 수 있는 최근 60초 안에 접수한
    주문이다. OPEN 목록을 받지 못하면 이 서버가 미체결로 아는 최근 7일의 주문을 모두 넣는다. 모든 주문이 `DAY`라 그보다 오래된 것은 이미 끝났다.
  - 취소 접수는 취소가 아니다(브로커가 거부하거나 그 전에 체결될 수 있음). OPEN 목록에서 빠진 주문은 CLOSED 목록으로 최종 상태를 확인한다.
    CLOSED 목록에 있으면 상태와 관계없이 끝난 주문이다. 일부만 체결되고 끝난 주문은 `PARTIAL_FILLED`로 남을 수 있는데(명세), 취소가 접수된
    주문이면 나머지가 취소된 것으로 본다.
    단건 조회를 쓰지 않는 이유는, 취소한 뒤에도 원주문 ID가 `PENDING`으로 나온다는 실측이 있어서다(국내 주문, UNVERIFIED 참고).
  - `canceled`는 토스의 목록이나 답으로 취소가 확인된 주문만이다. `failed`는 그 밖의 결과이며 `code`로 구분한다: `already-filled`(취소되기 전에 전량 체결,
    남은 주문 아님), `cancel-pending`(접수됐지만 확정을 확인하지 못함), `still-open`(접수 뒤에도 남음), `not-requested`(마지막 조회에서 처음 보여
    취소를 보내지 못함), 그 밖은 토스 오류 코드. `orderId`가 빈 항목은 OPEN 목록을 끝내 받지 못했다는 뜻이다.

## 10. 알림 (Telegram), 모니터링, 백업

봇 토큰은 서버 공용 `TELEGRAM_BOT_TOKEN`, chat ID는 사용자별 설정. 백그라운드 큐로 보내 요청 경로를 막지 않는다.
대상: 체결(부분/전량), 주문 거부(REST 거부·WS `REJECTED`), 킬스위치 작동/해제, 서버 오류(500, 사용자별 분당 1회).
봇 토큰이 들어간 URL은 로그에 남기지 않는다.

### 토스 WS 끊김 (서버, `OutageMonitor`)

- 연결이 **3분** 넘게 돌아오지 않으면 그 사용자에게 한 번, 복구되면 한 번(끊긴 시간 포함) 알린다. 그보다 짧은 재연결은 알리지 않는다.
- 복구는 연결이 **60초** 이어진 뒤에 확정한다. 붙자마자 끊기기를 반복하는 연결은 끊김 한 번으로 묶이므로, 매번 "짧은 재연결"로
  보여 알림이 안 나가거나 끊김·복구가 번갈아 쏟아지는 일이 없다. 60초는 WS 재연결 백오프를 되돌리는 기준(3장)과 같다.
- 자격증명을 바꿔 스트림을 다시 만들어도 끊김은 이어지고(복구 알림이 나간다), 자격증명을 지우면 알림 없이 잊는다.
- 상태는 메모리에만 둔다. 끊긴 중에 서버를 재시작하면 3분을 새로 세므로 끊김 알림이 다시 오거나 복구 알림이 빠질 수 있다.
- 판정은 `TossStream`이 알리는 상태를 따른다. TCP가 끊긴 줄 모르는 반쯤 열린 연결은 `PING` 무응답으로 최대 약 80초 뒤에 끊김으로 바뀐다(3장).

### 서버 다운 (호스트, `deploy/scripts/healthcheck.sh`)

- 서버가 죽어도 알려야 하므로 컨테이너 밖에서 systemd timer가 1분마다 컨테이너 상태와 `/health`를 확인한다. 상주 프로세스가 없고,
  호스트 포트를 열지 않도록 컨테이너 IP로 직접 부른다.
- 3회 연속 실패하면 운영자 채팅(`OPS_TELEGRAM_CHAT_ID`)에 한 번, 복구되면 한 번 알린다. 텔레그램 발송에 실패하면 다음 회차에 다시 보낸다.
- 실패 횟수와 알림 여부는 tmpfs(`/run`)에 둔다. 디스크가 가득 차면 서버도 문제를 겪기 쉬운데, 그때 횟수를 못 적어 알림이 빠지거나 반복되지
  않게 하기 위해서다. 재부팅하면 새로 센다.
- 백업과 따로 설치한다. 텔레그램 없이 백업만 돌릴 수 있다.
- VPS가 꺼지면 이 스크립트도 멈춘다. 한계와 대안(Cloudflare 터널 상태 알림 등)은 `deploy/OPERATIONS.md`.

### 백업 (호스트, `deploy/scripts/backup.sh`)

- 매일 06:30 KST에 `VACUUM INTO`로 한 시점의 스냅샷을 뜬다. `-wal`에만 있는 내용도 들어가고, 서버를 막지 않으며, 서버가 쓰는 중에도
  다시 시작하지 않는다(`.backup`은 다른 연결이 쓰면 처음부터 다시 복사한다). 무결성 검사를 통과한 것만 gzip으로 남기고 최근 14개를 둔다.
- 위치는 `/var/backups/tqtr`(root 전용). `.env`가 있는 `/opt/tqtr` 밖이라 백업 폴더를 통째로 옮겨도 `TQTR_SECRET_KEY`가 따라가지 않는다.
  키는 비밀번호 관리자에 따로 보관한다.
- 서버가 뚫려도 백업은 지키도록, 컨테이너가 쓸 수 있는 `data/`의 DB는 root가 아니라 컨테이너 사용자(10001) 권한의 `sqlite3`로 연다.
  SQLite는 DB 옆의 저널에 적힌 파일을 지울 수 있기 때문이다(3.46.1 이하는 이름을 검사하지 않는다). 백업 폴더에는 10001이 들어갈 수 없다.
- Litestream 같은 상시 복제는 쓰지 않는다. 상주 프로세스와 외부 저장소가 필요하고, 주문·체결은 토스에서 다시 동기화할 수 있어 하루 단위면
  된다. 다시 동기화한 구간의 부분 체결은 주문당 1건으로 합쳐져, 손익 합계는 같아도 거래 수·승률·손익비는 달라질 수 있다.

## 11. 서버 API 계약 (웹 ↔ 서버)

모든 경로는 `/api/` 아래, JSON. 웹은 같은 origin `/api/...`를 호출한다(`VITE_API_BASE`가 비어 있으면 same-origin).
오류는 HTTP 4xx/5xx + `{"error":{"code":string,"message":string}}`(message는 사용자에게 바로 보여줄 한국어).
숫자 값(가격·수량·금액)은 JSON number, 시각은 epoch 밀리초(number). 차트 캔들 `time`만 epoch **초**.

**종목**(`symbol`): 시세·작도·주문 목록·체결·손익·보유 요청은 `symbol`이 없으면 `TQQQ`다. 서버를 웹보다 먼저 배포하는데, 이미 열린 옛 웹은 종목을 모르고
받은 것을 모두 TQQQ로 보여 주기 때문이다. 응답에는 답한 종목이 `symbol`로 들어 있다. `ALL`은 표에 적은 경로에서만 쓰며 세 종목을 함께 준다.
새 주문만은 `symbol`이 필수다(9장).

| 메서드 | 경로 | 요청 | 응답 |
|---|---|---|---|
| GET | `/health` (인증 없음) | | `{"ok":true}` |
| GET | `/api/me` | | `{email, settings:Settings, killSwitch:KillSwitch, credentialsConfigured:boolean, stream:StreamStatus}` |
| GET | `/api/settings` | | `Settings` |
| POST | `/api/settings` | `{confirmOrders?:boolean, telegramChatId?:string\|null, ui?:object}` | `Settings` |
| GET | `/api/credentials` | | `Credentials` |
| POST | `/api/credentials` | `{clientId:string, clientSecret:string}` | `Credentials` |
| DELETE | `/api/credentials` | | `Credentials` |
| POST | `/api/credentials/test` | | `{ok:true, tokenExpiresAt:number, accountSeq:number}` |
| POST | `/api/telegram/test` | | `{ok:true}` |
| GET | `/api/market/candles?symbol=&interval=1m\|5m\|1h\|1d&count=1..2000&before=<epoch 초>` | | `{symbol, interval, candles:Candle[], more:boolean, revision:number}` (오래된→최신 정렬, 아래) |
| GET | `/api/market/orderbook?symbol=` | | `Orderbook` |
| GET | `/api/market/trades?symbol=&count=1..50` | | `{symbol, trades:Trade[]}` (최신→오래된) |
| GET | `/api/market/price?symbol=` | | `{symbol, lastPrice:number, time:number\|null}` |
| GET | `/api/account/holdings?symbol=` | | `{symbol, position:Holding\|null}` |
| GET | `/api/account/holdings?symbol=ALL` | | `{symbol:"ALL", positions:(Holding & {symbol})[]}` (보유한 종목만) |
| GET | `/api/account/buying-power` | | `{currency:"USD", cashBuyingPower:number}` |
| GET | `/api/orders?symbol=\|ALL&status=OPEN\|CLOSED` | | `{symbol, orders:Order[]}` (`CLOSED`는 종목마다 토스가 주는 첫 100건) |
| POST | `/api/orders` | `{symbol:"TQQQ"\|"QQQ"\|"SQQQ" (필수), side:"BUY"\|"SELL", orderType:"LIMIT"\|"MARKET", quantity:number\|string, price?:number\|string, clientOrderId?:string}` | `{orderId, clientOrderId}` |
| POST | `/api/orders/{orderId}/modify` | `{price:number\|string}` | `{orderId}` (새 orderId) |
| POST | `/api/orders/{orderId}/cancel` | | `{orderId}` |
| GET | `/api/killswitch` | | `KillSwitch` |
| POST | `/api/killswitch` | `{active:boolean, cancelOpenOrders?:boolean}` | `KillSwitch & {canceled:string[], canceledOrders:{orderId,symbol}[], failed:{orderId,symbol:string\|null,code,message}[]}` (`canceled`는 옛 웹용) |
| GET | `/api/drawings?symbol=` | | `{symbol, data:any\|null, updatedAt:number\|null}` |
| POST | `/api/drawings` | `{symbol, data:any}` (≤256KB) | `{symbol, updatedAt}` |
| POST | `/api/sync` | | `{orders:number, newFills:number, lastSyncAt:number}` |
| GET | `/api/fills?symbol=\|ALL` | | `{symbol, fills:Fill[]}` (오래된→최신) |
| GET | `/api/stats?symbol=\|ALL` | | `Stats` |
| GET | `/api/stream?symbols=QQQ,…` | | SSE (아래) |

봉 요청: `before`는 그 시각 앞의 봉만 준다(그 봉은 빼고). 없으면 최신 봉이다. 서버가 `count`보다 적게 줄 수 있으니 끝은 `more:false`로만 판단한다.
`revision`이 다른 두 응답은 수정주가 기준이 달라 이어 붙이면 안 된다. `count` 대신 옛 웹의 `pages=1..10`(200개씩)도 받는다.

타입:

```ts
type Settings = { confirmOrders: boolean; telegramChatId: string | null; ui: Record<string, unknown> };
type KillSwitch = { active: boolean; activatedAt: number | null };
type StreamStatus = { state: 'idle' | 'connecting' | 'open' | 'error'; message: string | null };
type Credentials = { configured: boolean; clientIdMasked: string | null; secretMasked: string | null;
  updatedAt: number | null; accountSeq: number | null;
  token: { status: 'none' | 'valid' | 'expired'; expiresAt: number | null } };
type Candle = { time: number /* epoch 초, 봉 시작 */; open: number; high: number; low: number; close: number; volume: number };
type Orderbook = { symbol: string; time: number | null; asks: { price: number; volume: number }[]; bids: { price: number; volume: number }[] };
type Trade = { symbol: string; price: number; volume: number; time: number };
type Holding = { quantity: number; averagePrice: number; lastPrice: number; marketValue: number;
  unrealizedPnl: number; unrealizedPnlRate: number; unrealizedPnlAfterCost: number };
type Order = { orderId: string; clientOrderId: string | null; symbol: string; side: 'BUY' | 'SELL';
  orderType: 'LIMIT' | 'MARKET'; status: string; price: number | null; quantity: number;
  filledQuantity: number; averageFilledPrice: number | null; orderedAt: number; canceledAt: number | null };
type Fill = { orderId: string; symbol: string; side: 'BUY' | 'SELL'; quantity: number; price: number; commission: number; tax: number; time: number };
type TradeRecord = { time: number; orderId: string; symbol: string; quantity: number; price: number; averageCost: number; pnl: number };
type PeriodStats = { // 정의는 7장
  from: number | null /* 기간 시작, 'all'은 null */;
  tradeCount: number; wins: number; losses: number; winRate: number | null; totalRealized: number;
  avgWin: number | null; avgLoss: number | null; payoffRatio: number | null;
  maxWin: TradeRecord | null; maxLoss: TradeRecord | null;
  maxDrawdown: { amount: number /* ≥ 0 */; peakTime: number | null /* null: 기간 시작(0) */; troughTime: number | null } | null;
  // 거래가 없으면 null. 내려간 적이 없으면 amount 0, 두 시각 null
  avgHoldingMs: number | null };
type Stats = {
  symbol: string; // 'ALL'이면 세 종목 합계(7장)
  asOf: number; lastSyncAt: number | null; currency: 'USD'; basis: 'moving-average';
  periods: { '1w': PeriodStats; '1m': PeriodStats; '3m': PeriodStats; ytd: PeriodStats; all: PeriodStats };
  daily: { date: string /* YYYY-MM-DD KST */; pnl: number; trades: number }[];
  monthly: { month: string /* YYYY-MM */; pnl: number; trades: number }[];
  equityCurve: { time: number; cumulative: number }[];
  trades: TradeRecord[]; // 최신 200건, 최신→오래된
  positions: { symbol: string; quantity: number; averagePrice: number; unmatchedSellQuantity: number }[]; // 기록된 체결 기준
  // 한 종목일 때만:
  position?: { quantity: number; averagePrice: number };
  unmatchedSellQuantity?: number;
};
```

SSE `/api/stream` 이벤트(`event:` 이름, `data:` JSON). `trade`와 `orderbook`은 `symbols`로 요청한 종목만, 요청이 없으면 TQQQ만 온다(3장):

| event | data |
|---|---|
| `hello` | `{email}` |
| `status` | `StreamStatus` (토스 WS 상태) |
| `trade` | `Trade` |
| `orderbook` | `Orderbook` |
| `order` | `{event:string, order:Order}` (토스 personal:order 이벤트명: PENDING, PARTIAL_FILL, FILL, CANCELED, REPLACED, REJECTED …) |
| `fill` | `Fill` |
| `killswitch` | `KillSwitch` |

서버 고유 오류 코드: `unauthorized`(401), `bad-request`(400), `symbol-not-allowed`(400), `kill-switch-active`(423),
`credentials-missing`(409), `credentials-changed`(409), `not-found`(404), `rate-limited`(429), `telegram-not-configured`(409),
`upstream-unavailable`(502), `upstream-invalid`(502), `busy`(503, 차트 요청이 밀림), `internal-error`(500). 그 외는 토스 오류 코드를 그대로 쓴다.
킬스위치 응답의 `failed[].code`는 9장을 본다.

## 12. 환경 변수 (server)

| 변수 | 필수 | 설명 |
|---|---|---|
| `PORT` | | 기본 8080 |
| `DB_PATH` | | 기본 `/data/tqtr.db` |
| `MARKET_DB_PATH` | | 봉 캐시 파일. 기본은 `DB_PATH`와 같은 폴더의 `market.db`. `DB_PATH`와 달라야 함 |
| `TQTR_SECRET_KEY` | ✓ | AES-256-GCM 키, 32바이트 base64. `openssl rand -base64 32` |
| `CF_ACCESS_TEAM_DOMAIN` | ✓ | Zero Trust 팀 도메인. 예: `your-team.cloudflareaccess.com` |
| `CF_ACCESS_AUD` | ✓ | API Access 앱(`tqtr-api.example.com`) AUD 태그 |
| `CF_ACCESS_WEB_AUD` | 프록시 사용 시 ✓ | 웹 Access 앱(`tqtr.example.com`) AUD 태그(쉼표로 여러 개) |
| `CF_ACCESS_SERVICE_TOKEN_ID` | `CF_ACCESS_WEB_AUD` 설정 시 ✓ | Pages Function이 쓰는 서비스 토큰 Client ID. 이 토큰만 프록시 경로를 쓸 수 있음 |
| `TELEGRAM_BOT_TOKEN` | | 없으면 알림 끔 |
| `TOSS_API_BASE` / `TOSS_WS_URL` | | 기본 `https://openapi.tossinvest.com` / `wss://openapi-ws.tossinvest.com/ws/v1` |
| `SSE_PORT` | | 기본 8081. `/api/stream` 전용 이벤트 루프 포트(`PORT`와 달라야 함) |
| `TQTR_ALLOWED_ORIGINS` | ✓ | 상태 변경 요청의 허용 Origin(쉼표로 여러 개, 끝에 `/` 없이). 예: `https://tqtr.example.com` |

필수 값이 없으면 서버는 빠진 변수 이름을 로그에 남기고 시작하지 않는다(종료 코드 2).

Pages Function 환경 변수: `TQTR_API_ORIGIN`(예: `https://tqtr-api.example.com`, `web/wrangler.toml`에 적음), `CF_ACCESS_CLIENT_ID`,
`CF_ACCESS_CLIENT_SECRET`(secret). 하나라도 비면 프록시는 `500 proxy-misconfigured`로 답한다.

## 13. 테스트

`server/tests`의 ctest 대상(Dockerfile 빌드 단계에서 실행, 실패 시 이미지 빌드 실패):
- `test_jwt`: 정상, 위조 서명, 변조 payload, 만료, nbf 미래, aud 불일치, iss 불일치, alg≠RS256, 모르는 kid, 서비스 토큰+사용자 JWT 경로.
- `test_crypto`: AES-256-GCM 왕복, 변조 감지, AAD(다른 사용자) 불일치, 잘못된 키 길이.
- `test_store`: 사용자 격리(자격증명·설정·킬스위치·작도·주문·체결·SSE 이벤트), 체결 중복 방지와 비용·시각 보정, 느린 구독자의 주문 이벤트 보존,
  마이그레이션 멱등과 v1→v2→v3, 종목별 작도.
- `test_config`: 웹 AUD가 있는데 서비스 토큰 ID가 없으면 기동 실패, 허용 Origin이 없거나 형식이 틀리면 기동 실패, 봉 캐시 파일 경로.
- `test_candles`: 가짜 토스 봉으로 과거로 이어 받기(빠짐·중복 없음, 끝에서 멈춤), 진행 중·막 끝난 봉, 거래 없는 시간과 안 받은 구간, 분할·배당 감지,
  쓰기 실패와 겹친 분할, 모으는 사이 다른 요청이 찾은 분할, 사용자별 분리, 자격증명 교체·삭제, 재시작 뒤 재사용, 손상, 전체 파일 용량 상한, 도중 실패,
  밀린 요청 거절.
- `test_routes`: 실제 HTTP 서버로 `symbol`이 없는 요청(옛 웹)은 TQQQ만, 목록 밖 종목 거부, 종목 없는 주문 거부, `ALL` 합계, 저장된 봉은 그것을 받은
  사용자와 자격증명에만, 토큰을 기다리는 봉 요청도 동시 실행 제한에 포함.
- `test_trading`: 상태를 가진 가짜 토스로 킬스위치(켜는 즉시 차단, 진행 중 주문·정정과의 순서, 켜기·끄기 경합, 목록 실패·시간 초과 시 취소,
  최종 상태 보고, 세 종목 일괄 취소와 일부 실패), 정정·취소의 종목 검사, 정정 주문과 정정 사슬의 체결분(여러 종목 동시), 자격증명 교체 경합, 체결 순서,
  동기화 범위(QQQ·SQQQ 첫 전체 동기화, 한 종목만 실패), 계좌·토큰 선택.
- `test_ws`: 로컬 WS 서버에서 토큰 갱신·`auth-revoked`·핸드셰이크 401이 반복될 때 재연결 간격, `PING` 무응답 시 재연결과 조용한 연결 유지, 세 종목 구독과 이벤트의 종목.
- `test_outage`: 토스 연결 끊김 알림의 상태 전이(3분 뒤 한 번, 60초 유지 뒤 복구 한 번, 붙었다 끊기기 반복, 자격증명 삭제).
- `test_pnl`: 이동평균단가, 부분 매도, 수수료 배분, 기록 이전 보유분 매도, 일별/월별(KST), 승률·손익비, 기간별 집계·최대 낙폭·평균 보유 시간, 종목별 분리와 합계.
- `test_risk`: 세 종목 외·종목 생략 거부, 수량·가격 규칙, 킬스위치가 신규 주문을 막고 토스 호출이 일어나지 않음(가짜 transport), 정정·취소 허용.
- `test_csrf`: CSRF 규칙 표, 실제 HTTP 서버에 교차 사이트 text/plain·urlencoded POST(주문, 킬스위치 해제)를 보내 415/403이고 핸들러가 호출되지 않음.
- `test_sse`: 401/404/405, 사용자별 이벤트 분리, 요청한 종목의 시세만 전송(요청이 없으면 TQQQ), 스트림 150개를 루프 스레드 하나로 처리, 사용자별 상한(새 연결 429, 기존 스트림 유지,
  탭을 닫으면 자리 회수), 전체 상한 503,
  JWT 만료·수명 상한 시 연결 종료, 파일 디스크립터 부족 시 CPU 사용량, 떠난 연결의 인증 생략.

그 밖의 CI: `deploy/tests/test_scripts.sh`(백업·복원·감시 스크립트, `deploy.yml`), 웹 타입 검사와 빌드(`web.yml`).

## 14. 확인하지 못한 것

`docs/UNVERIFIED.md` 참고.
