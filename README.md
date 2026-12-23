# tqtr

*tqtr is a self-hosted web app for trading three US ETFs (TQQQ, QQQ, SQQQ) by hand through the Toss Securities Open API: a real-time chart and order book, limit and market orders, a kill switch, and realized P&L. It has a C++20 server, a React front end, and Cloudflare Access in front of both. It is an unofficial project, not affiliated with or endorsed by Toss Securities, and it is not investment advice. It sends orders that spend real money, and **it has never been tested with a live order**. The UI and the documentation are in Korean.*

> [!WARNING]
> - **실제 돈이 나가는 주문을 보내는 소프트웨어입니다.** 토스증권 자격증명을 넣으면 화면에서 누른 주문이 실제 계좌로 나갑니다.
> - **실주문은 한 번도 시험하지 않았습니다.** 주문·정정·취소·킬스위치는 가짜 토스 응답을 쓰는 자동 테스트로만 확인했습니다. 확인하지 못한 항목은
>   [docs/UNVERIFIED.md](docs/UNVERIFIED.md)에 있습니다.
> - **비공식 프로젝트입니다.** 토스증권과 아무 관계가 없고 토스증권이 보증하거나 지원하지 않습니다.
> - **투자 권유가 아닙니다.** TQQQ와 SQQQ는 나스닥 100 지수의 하루 수익률의 3배, −3배를 목표로 하는 고위험 상품입니다.
> - **토스증권 Open API 약관은 사용자가 직접 확인해야 합니다.** 특히 시세를 남에게 보여 주거나 여러 사람이 함께 쓰려면, 자기 용도가 허용되는지
>   먼저 확인하세요.
>
> 손실을 포함한 모든 결과는 사용자의 책임이며, 소프트웨어는 [LICENSE](LICENSE)에 적힌 대로 아무 보증 없이 제공됩니다.

## 무엇인가요

서버에 직접 설치해 자기 토스증권 계좌로 쓰는 수동 매매 화면입니다. 자동 매매 기능은 없습니다. 로그인은 Cloudflare Access가 맡고, 사용자마다 자기
Client ID/Secret을 등록합니다. 설정·주문 기록·시세 캐시는 사용자별로 나뉩니다.

공개해 둔 서비스는 없습니다. 쓰려면 직접 배포해야 합니다.

## 화면

가짜 API 서버의 예시 데이터로 찍은 사진입니다. 계좌와 시세는 실제 값이 아니며, 맨 위 메뉴 줄은 잘라냈습니다.

![매매 화면: 왼쪽 차트, 가운데 호가와 체결, 오른쪽 주문 패널과 킬스위치, 아래 미체결 주문](docs/images/trade-desktop.png)

![대시보드: 기간별 실현손익과 승률, 현재 보유, 손익 곡선, 일별·월별 손익](docs/images/dashboard.png)

<details>
<summary>휴대전화 화면</summary>

<img src="docs/images/trade-mobile.png" alt="휴대전화 매매 화면: 차트, 호가, 주문 패널, 킬스위치가 한 줄로 이어짐" width="300">

</details>

## 주요 기능

- **차트**: 1분·5분·1시간·1일 봉, 왼쪽으로 넘기면 이전 봉을 이어서 불러옴. 보조지표 6종(MA, EMA, 볼린저, 거래량, RSI, MACD), 작도 도구 12종과 종목별
  저장, 내 체결 표시
- **호가와 체결**: 실시간 호가, 스프레드, 잔량 비율, 가격별 내 미체결 주문. 호가를 누르면 주문 가격에 들어감
- **주문**: 지정가·시장가 매수와 매도, 가격 정정, 취소. 주문 확인창(설정에서 끌 수 있음). 응답을 받지 못해 결과를 모르는 주문은 따로 알리고, 같은
  내용을 다시 보내면 중복 접수를 막는 ID를 다시 씀
- **킬스위치**: 켜는 즉시 신규 주문을 막고, 선택하면 세 종목의 미체결 주문을 모두 취소한 뒤 주문별 결과를 보여 줌
- **대시보드**: 기간·종목별 실현손익, 승률, 손익비, 최대 낙폭, 평균 보유 시간, 일별·월별 손익(이동평균단가 기준, 세무용 아님)
- **알림(선택)**: 체결, 주문 거부, 킬스위치, 실시간 연결 끊김을 텔레그램으로 보냄
- **운영 스크립트**: SQLite 매일 백업과 복원, 서버 다운 감시

## 구조

```mermaid
flowchart LR
  B["브라우저"] -->|"같은 origin /api"| P["Cloudflare Pages<br/>React 화면 + API 프록시"]
  P -->|"서비스 토큰 + 사용자 JWT"| A["Cloudflare Access<br/>+ Tunnel"]
  A --> S["C++ 서버<br/>(Docker)"]
  S -->|"REST, WebSocket"| T["토스증권 Open API"]
  S --> D[("SQLite")]
  S -.->|"알림"| G["Telegram"]
```

브라우저는 API 서버를 직접 부르지 않습니다. 화면과 같은 주소의 `/api`를 부르면 Pages Function이 서버로 전달하고, 실시간 시세와 체결은 SSE로 돌아옵니다.
이렇게 정한 이유는 [docs/DESIGN.md](docs/DESIGN.md)에 있습니다.

| 폴더 | 내용 |
|---|---|
| [`server/`](server) | C++20 API 서버와 테스트. 인증, 주문, 킬스위치, 손익 계산, 토스 REST·WebSocket 연동 |
| [`web/`](web) | React 화면과 `/api` 프록시(Pages Function) |
| [`deploy/`](deploy) | Docker Compose, 백업·복원·감시 스크립트와 systemd 유닛, 배포 문서 |
| [`docs/`](docs) | 설계 문서, 검증되지 않은 항목 |

## 기술 스택

| 부분 | 사용한 것 |
|---|---|
| 서버 | C++20, cpp-httplib, IXWebSocket, nlohmann/json, SQLite(WAL), OpenSSL 3, CMake |
| 웹 | TypeScript, React 19, Vite, TanStack Query·Form·Router, KLineChart 10 |
| 인프라 | Docker Compose, Cloudflare Pages·Access·Tunnel, GitHub Actions |

## 로컬 실행

서버는 Cloudflare Access가 서명한 JWT가 없는 요청을 모두 거부하고, 로컬용 우회 로그인은 없습니다. 그래서 로컬에서는 **서버와 화면을 따로** 빌드하고 띄워
볼 수 있을 뿐, 로그인과 매매까지 이어서 써 보려면 [배포](#배포)해야 합니다.

### 서버

Linux 전용입니다(`accept4`, `pipe2` 등을 씁니다). 다른 운영체제에서는 Docker를 씁니다.

```bash
docker build -t tqtr-server:local ./server     # 컴파일하고 ctest까지 실행. 하나라도 실패하면 빌드가 실패
```

직접 빌드하려면 CMake 3.22 이상, C++20 컴파일러(CI는 Debian 12의 GCC), Git, SQLite3와 OpenSSL 3 개발 패키지가 필요합니다.

```bash
sudo apt install build-essential cmake git libsqlite3-dev libssl-dev
cmake -S server -B server/build -DCMAKE_BUILD_TYPE=Debug -DTQTR_BUILD_TESTS=ON
cmake --build server/build --parallel

export TQTR_SECRET_KEY="$(openssl rand -base64 32)"
export TQTR_ALLOWED_ORIGINS=https://tqtr.example.com
export CF_ACCESS_TEAM_DOMAIN=your-team.cloudflareaccess.com CF_ACCESS_AUD=placeholder
DB_PATH=./tqtr.db ./server/build/tqtr_server
```

다른 터미널에서 `curl http://localhost:8080/health`를 부르면 `{"ok":true}`가 나옵니다. 위 값은 서버를 띄워 보기 위한 예시라 `/api` 조회는 모두 401입니다.
필수 변수가 빠지면 서버는 그 이름을 로그에 남기고 시작하지 않습니다. 전체 목록은 [docs/DESIGN.md](docs/DESIGN.md) 12장에 있습니다.

### 웹

Node.js 22 이상과 pnpm 9가 필요합니다.

```bash
cd web
pnpm install
pnpm dev        # 화면만 뜨고 데이터 요청은 실패함
```

## 테스트

```bash
ctest --test-dir server/build --output-on-failure    # 서버. 위에서 빌드한 뒤 실행
(cd web && pnpm typecheck && pnpm exec vite build)   # 웹 타입 검사와 빌드. 웹 자동 테스트는 없음
bash deploy/tests/test_scripts.sh                    # 백업·복원·감시 스크립트(sqlite3와 gzip 필요)
```

서버 테스트는 JWT 검증, CSRF, 암호화, 사용자 격리, 주문 규칙, 킬스위치 경합, 체결 중복 방지, 손익, 과거 봉, SSE, WebSocket 재연결을 다룹니다. 토스 응답은
모두 가짜입니다. GitHub Actions가 바뀐 부분에 맞춰 같은 검사를 돌립니다.

## 배포

준비물은 공인 IPv4가 있는 Linux 서버, Cloudflare 계정과 도메인, 토스증권 Open API 자격증명입니다.

1. [deploy/README.md](deploy/README.md): Cloudflare Access·Tunnel·Pages 설정부터 서버 기동과 확인까지
2. [deploy/OPERATIONS.md](deploy/OPERATIONS.md): 백업, 복원, 키 보관, 서버 다운 감시

미리 만든 서버 이미지는 제공하지 않습니다. 직접 빌드하거나, fork한 저장소에서 워크플로를 실행해 자기 GHCR에 올립니다.

## 보안 구조

- **인증**: 서버는 Cloudflare Access JWT의 서명(RS256)·발급자·대상·만료를 직접 검증합니다. 프록시를 거친 요청은 서비스 토큰 JWT와 사용자 JWT가 모두
  맞아야 하므로, 서비스 토큰만으로는 사용자 행세를 할 수 없습니다. 인증 없이 열린 경로는 `/health`뿐입니다.
- **CSRF**: 상태를 바꾸는 요청은 프록시와 서버가 각각 `Origin`과 `Content-Type`을 검사합니다. 허용할 Origin(`TQTR_ALLOWED_ORIGINS`)은 기본값이 없고, 빠지면
  서버가 시작하지 않습니다.
- **비밀값**: 토스 Client Secret과 접근 토큰은 AES-256-GCM으로 암호화해 저장하고 API 응답과 로그에 넣지 않습니다. 이메일, 토스 Client ID와
  계좌 식별 번호(`accountSeq`), 주문·체결 기록, 텔레그램 chat ID는 DB에 평문으로 있고, 로그에는 사용자 이메일이 남습니다.
- **사용자 격리**: 모든 사용자 데이터 조회에 사용자 이메일이 들어가고, 암호문은 이메일에 묶여 다른 사용자 행으로 옮기면 풀리지 않습니다.
- **네트워크**: 서버 컨테이너는 호스트 포트를 열지 않고 Cloudflare Tunnel로만 연결되며, 비루트 사용자로 실행됩니다.

서버를 관리하는 사람은 암호화 키와 DB를 모두 가지므로 사용자의 토스 자격증명을 풀 수 있습니다. 믿을 수 있는 사람의 서버에만 자격증명을 등록하세요.
취약점은 [SECURITY.md](SECURITY.md)에 적힌 방법으로 알려 주세요.

## 알려진 한계

**검증**: 실제 배포본에서는 조회 기능만 확인했습니다(2026-12-22). 세 종목의 호가와 네 주기의 과거 봉, 매수 가능 금액, 최근 체결, 대시보드
조회와 Cloudflare를 거친 로그인, 실시간 시세 수신이 동작했습니다. 다음은 확인하지 못했습니다.

- 실제 주문·정정·취소·킬스위치, 체결 동기화(확인할 때 체결이 0건이었음)
- 주식을 보유한 상태의 보유 조회, 실제 사이트 화면에서 차트 주기 바꾸기
- 정규장의 호가 깊이(프리마켓에는 매수·매도 한 줄씩만 왔음)
- 실제 휴대전화에서의 사용, 실시간 연결의 장시간 유지

전체 목록과 확인 방법은 [docs/UNVERIFIED.md](docs/UNVERIFIED.md)에 있습니다.

**범위**

- 종목은 TQQQ, QQQ, SQQQ뿐이고 주문은 당일 유효(DAY)만 됩니다. 정정은 가격만 됩니다.
- 주문 금액·수량 한도 설정이 없습니다(한 번에 100,000주까지 통과). 위험 관리 기능은 킬스위치와 주문 확인창뿐입니다.
- 손익은 주식 분할·병합, 환율, 세금을 반영하지 않습니다. 세금 신고에 쓸 수 없습니다.
- 주문 잠금이 서버 메모리에 있어 서버는 하나만 띄워야 합니다.
- 화면과 오류 안내는 한국어뿐입니다.

**고치지 않은 문제**

| 상황 | 결과 |
|---|---|
| 응답을 받지 못한 주문이 있고 토스의 미체결 목록에 아직 나타나지 않음 | 킬스위치가 그 주문을 취소하지 못하고, 남은 주문이 없는 것처럼 답함 |
| 토스 실시간 연결이 돌아온 직후의 주문 동기화가 실패함 | 다음 재연결이나 직접 동기화 전까지 다시 시도하지 않아, 끊긴 동안의 체결이 늦게 보임 |
| 토큰을 미리 갱신하는 데 실패함(보통 만료 전 5분) | 아직 유효한 기존 토큰도 쓰지 않아 그동안 토스 호출이 실패함 |
| 토스가 `orders`가 빠진 정상(200) 응답을 줌 | 오류가 아니라 빈 주문 목록으로 처리함 |
| 한 사용자가 다른 토스 계정의 자격증명으로 바꿈 | 두 계정의 체결이 한 손익에 섞이고, 새 계정은 최근 7일치만 동기화됨 |

킬스위치를 쓴 뒤에는 토스 앱에서 미체결 주문을 직접 확인하세요.

## 라이선스

[MIT](LICENSE). 웹 번들에 들어가는 라이브러리의 고지는 [web/public/THIRD_PARTY_NOTICES.txt](web/public/THIRD_PARTY_NOTICES.txt)에 있고, 서버
이미지에는 tqtr과 링크된 라이브러리의 라이선스가 `/app/licenses`에 들어 있습니다.

토스증권, TradingView 등 이 문서에 나온 이름은 각 소유자의 상표입니다.
