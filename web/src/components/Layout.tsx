import { useQueryClient } from '@tanstack/react-query';
import { Link, Outlet } from '@tanstack/react-router';
import { useSessionExpired } from '../api/client';
import {
  PlaceOrderContext,
  queryKeys,
  useKillSwitch,
  useMe,
  usePlaceOrder,
  useSaveDrawings,
  useSetKillSwitch,
} from '../api/queries';
import type { DrawingsResponse, StreamStatus } from '../api/types';
import { fmtKst } from '../lib/format';
import { useUnsavedDrawings, type UnsavedDrawings } from '../lib/unsavedDrawings';
import { useRealtime } from '../realtime/store';
import { ErrorText } from './ErrorText';

const TOSS_STATE_LABEL: Record<StreamStatus['state'], string> = {
  idle: '대기',
  connecting: '연결 중',
  open: '연결됨',
  error: '오류',
};

function StreamIndicator() {
  const sse = useRealtime((s) => s.sse);
  const toss = useRealtime((s) => s.toss);
  const me = useMe();
  const status = toss ?? me.data?.stream ?? null;

  if (sse !== 'open') {
    return (
      <span className="status-pill" data-state="error" title="브라우저 ↔ 서버 실시간 연결">
        <i className="dot" />
        서버 {sse === 'connecting' ? '연결 중' : '재연결 중'}
      </span>
    );
  }
  return (
    <span className="status-pill" data-state={status?.state ?? 'idle'} title={status?.message ?? '토스 실시간 연결 상태'}>
      <i className="dot" />
      토스 실시간 {status ? TOSS_STATE_LABEL[status.state] : '확인 중'}
      {status?.message && status.state === 'error' ? ` · ${status.message}` : ''}
    </span>
  );
}

function KillSwitchBanner() {
  const ks = useKillSwitch();
  const setKs = useSetKillSwitch();
  if (!ks.data?.active) return null;
  return (
    <div className="banner banner-danger">
      <strong>킬스위치 작동 중</strong>
      <span>신규 주문이 차단됩니다 (정정·취소는 가능). 작동 시각 {fmtKst(ks.data.activatedAt)}</span>
      <button className="btn btn-sm" disabled={setKs.isPending} onClick={() => setKs.mutate({ active: false })}>
        {setKs.isPending ? '해제 중…' : '킬스위치 해제'}
      </button>
      <ErrorText error={setKs.error} />
    </div>
  );
}

function UnsavedDrawingsBanner({ symbol, data, error }: UnsavedDrawings) {
  const qc = useQueryClient();
  const save = useSaveDrawings(symbol);
  // More may have been drawn since that save failed. Saves run one after the other, so the old drawings would come last
  // and replace the new ones. The Query cache always has what was saved last, whether or not that has succeeded yet.
  const saveAgain = () => save.mutate(qc.getQueryData<DrawingsResponse>(queryKeys.drawings(symbol))?.data ?? data);
  return (
    <div className="banner banner-warn" role="alert">
      <span>
        <strong>{symbol}</strong> 작도를 저장하지 못했습니다. 저장하지 않고 새로고침하면 마지막 변경이 사라집니다.
      </span>
      <ErrorText error={error} />
      <button type="button" className="btn btn-sm" disabled={save.isPending} onClick={saveAgain}>
        {save.isPending ? '저장 중…' : '다시 저장'}
      </button>
    </div>
  );
}

export function Layout() {
  const sessionExpired = useSessionExpired();
  const unsavedDrawings = useUnsavedDrawings();
  const placeOrder = usePlaceOrder();
  const me = useMe();
  const ks = useKillSwitch();
  const ksActive = ks.data?.active ?? me.data?.killSwitch.active ?? false;

  return (
    <div className="app">
      <header className="app-header">
        <span className="brand">tqtr</span>
        <nav className="nav">
          <Link to="/trade" activeProps={{ className: 'active' }}>
            매매
          </Link>
          <Link to="/dashboard" activeProps={{ className: 'active' }}>
            대시보드
          </Link>
          <Link to="/settings" activeProps={{ className: 'active' }}>
            설정
          </Link>
        </nav>
        <div className="header-right">
          <StreamIndicator />
          <span className={`ks-indicator ${ksActive ? 'on' : ''}`} title="킬스위치 상태">
            킬스위치 {ksActive ? 'ON' : 'OFF'}
          </span>
          {me.data && <span className="muted email">{me.data.email}</span>}
        </div>
      </header>

      {sessionExpired && (
        <div className="banner banner-danger">
          <strong>Cloudflare Access 세션이 만료되었습니다.</strong>
          <span>페이지를 새로고침해 다시 로그인해 주세요.</span>
          <button className="btn btn-sm" onClick={() => window.location.reload()}>
            새로고침
          </button>
        </div>
      )}
      <KillSwitchBanner />
      {me.data && !me.data.credentialsConfigured && (
        <div className="banner banner-warn">
          <span>토스증권 API 자격증명이 없습니다. 시세·주문을 쓰려면 먼저 등록하세요.</span>
          <Link to="/settings" className="btn btn-sm">
            설정으로
          </Link>
        </div>
      )}
      {me.error && !sessionExpired && (
        <div className="banner banner-warn">
          <ErrorText error={me.error} />
        </div>
      )}
      {unsavedDrawings.map((u) => (
        <UnsavedDrawingsBanner key={u.symbol} {...u} />
      ))}

      <main className="app-main">
        <PlaceOrderContext.Provider value={placeOrder}>
          <Outlet />
        </PlaceOrderContext.Provider>
      </main>
    </div>
  );
}
