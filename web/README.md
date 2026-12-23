# tqtr web

TQQQ·QQQ·SQQQ 수동 매매 웹 UI (매매 / 대시보드 / 설정). 설계와 API 계약은 [docs/DESIGN.md](../docs/DESIGN.md) §5, §11.

## 스택

- Vite + React 19 + TypeScript (strict)
- TanStack Query v5 (서버 상태), TanStack Form v1 (폼), TanStack Router (코드 기반 라우트 트리)
- KLineChart v10 (`klinecharts`, Apache-2.0) — `src/chart/`만 import한다. 나머지 코드는 `ChartAdapter` 인터페이스만 쓴다.
- 실시간: `EventSource('/api/stream')` 하나를 앱 전체가 공유, `useSyncExternalStore` 스토어 + `requestAnimationFrame` 묶음 갱신
- 스타일: 전역 CSS 한 장(`src/styles.css`, CSS 변수·다크 테마). UI 컴포넌트 라이브러리 없음.
- 패키지 매니저: pnpm 9 (`pnpm-lock.yaml` 커밋)

## 명령

```sh
pnpm install          # CI: pnpm install --frozen-lockfile
pnpm dev              # 개발 서버
pnpm typecheck        # tsc: src + functions(Pages Function)
pnpm build            # typecheck 후 vite build → dist/
pnpm preview
```

`pnpm dev`는 화면만 띄운다. `/api`가 없으므로 데이터 요청은 실패한다. 서버는 Cloudflare Access가 서명한 JWT가 없는 요청을 모두 거부하고
로컬용 우회 로그인은 없다. 그래서 전체를 함께 보려면 Access를 설정해 배포해야 한다([deploy/README.md](../deploy/README.md)).
`wrangler pages dev`를 쓸 때 서비스 토큰은 `.dev.vars`에 둔다(git에서 제외됨).

## 구조

- `src/api/` — fetch 클라이언트(`ApiError`, 401 → Access 세션 만료 배너), 엔드포인트, Query 키·훅
- `src/realtime/` — SSE 스토어. `order`/`fill` 이벤트는 orders·fills·holdings·buying-power·stats, `killswitch`는 killswitch·me 무효화
- `src/chart/` — KLineChart 어댑터(데이터 로더, 보조지표 켜고 끄기, 체결 마커, 작도 도구·저장)
- `src/lib/` — 봉 집계(1m → 5m/1h), 주문 규칙 검증, 숫자·시각(KST) 포맷
- `src/pages/` — `/trade`, `/dashboard`, `/settings`
- `functions/api/[[path]].ts` — 같은 origin `/api/*` 프록시(Pages Function)
- `public/_redirects` — SPA 히스토리 라우팅(`/* /index.html 200`)
- `public/THIRD_PARTY_NOTICES.txt` — 번들에 들어가는 KLineChart(LICENSE·NOTICE)·React·TanStack 고지 (설정 화면 "오픈소스 고지"에서 링크).
  이 패키지들의 버전을 바꾸면 함께 고친다.

## Cloudflare Pages 설정

- **Root directory**: `web`
- **Build command**: `pnpm build`
- **Build output directory**: `dist`
- **빌드 환경 변수**: `VITE_API_BASE`는 **비워 둔다**(같은 origin `/api/...` 호출, `.env.production`도 빈 값).
- **`wrangler.toml`에 적어 커밋하는 값**:
  - `name` = 자기 Pages 프로젝트 이름
  - `[vars]`의 `TQTR_API_ORIGIN` = API 주소. 예: `https://tqtr-api.example.com`. 비어 있으면 `/api`가 `500 proxy-misconfigured`로 답한다.
- **대시보드에 Secret으로 등록하는 값**(Settings → Variables and Secrets → Add → **Encrypt**, Production):
  - `CF_ACCESS_CLIENT_ID` = API Access 앱의 서비스 토큰 Client ID
  - `CF_ACCESS_CLIENT_SECRET` = 서비스 토큰 Client Secret
  - 둘 다 Secret이어야 한다. `wrangler.toml`이 있으면 일반 변수는 대시보드에서 고칠 수 없다.
  - Secret은 등록한 뒤의 배포부터 쓰인다. 첫 배포가 끝난 뒤 등록했으면 다시 배포한다. 그 전까지 `/api`는 `500 proxy-misconfigured`다.
- **Custom domains**: 웹 주소(예: `tqtr.example.com`)를 추가한다. 순서는 [deploy/README.md](../deploy/README.md) 4단계를 따른다.

브라우저는 `https://tqtr.example.com/api/...`만 부르고, Function이 사용자 Access JWT를 `X-Tqtr-User-Assertion`으로
옮기고 서비스 토큰을 붙여 API로 전달한다(DESIGN.md §2).
