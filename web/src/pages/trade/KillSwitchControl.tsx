import { useState } from 'react';
import { useKillSwitch, useSetKillSwitch } from '../../api/queries';
import type { KillSwitchResult } from '../../api/types';
import { ErrorText } from '../../components/ErrorText';
import { Modal } from '../../components/Modal';
import { fmtKst } from '../../lib/format';

export function KillSwitchControl() {
  const ks = useKillSwitch();
  const setKs = useSetKillSwitch();
  const [dialogOpen, setDialogOpen] = useState(false);
  const [cancelOpenOrders, setCancelOpenOrders] = useState(true);
  const [result, setResult] = useState<KillSwitchResult | null>(null);
  const active = ks.data?.active ?? false;
  const canceled = result?.canceledOrders?.map((o) => `${o.symbol} ${o.orderId}`) ?? result?.canceled ?? [];

  const openDialog = () => {
    setKs.reset();
    setResult(null);
    setCancelOpenOrders(true);
    setDialogOpen(true);
  };

  return (
    <div className={`panel killswitch ${active ? 'on' : ''}`}>
      <div className="panel-title">킬스위치</div>
      {active ? (
        <>
          <p className="danger-text">작동 중 · {fmtKst(ks.data?.activatedAt)}</p>
          <button type="button" className="btn btn-block" disabled={setKs.isPending} onClick={() => setKs.mutate({ active: false })}>
            {setKs.isPending ? '해제 중…' : '킬스위치 해제'}
          </button>
        </>
      ) : (
        <button type="button" className="btn btn-block btn-danger" disabled={!ks.data} onClick={openDialog}>
          킬스위치 작동
        </button>
      )}
      {!dialogOpen && <ErrorText error={setKs.error} />}
      <ErrorText error={ks.error} />

      <Modal
        open={dialogOpen}
        title="킬스위치 작동"
        onClose={() => setDialogOpen(false)}
        actions={
          result ? (
            <button type="button" className="btn" onClick={() => setDialogOpen(false)}>
              닫기
            </button>
          ) : (
            <>
              <button type="button" className="btn" disabled={setKs.isPending} onClick={() => setDialogOpen(false)}>
                취소
              </button>
              <button
                type="button"
                className="btn btn-danger"
                disabled={setKs.isPending}
                onClick={() => setKs.mutate({ active: true, cancelOpenOrders }, { onSuccess: setResult })}
              >
                {setKs.isPending ? '작동 중…' : '작동'}
              </button>
            </>
          )
        }
      >
        {result ? (
          <div className="ks-result">
            <p>킬스위치가 작동했습니다. 신규 주문이 차단됩니다.</p>
            {cancelOpenOrders && (
              <>
                <p>
                  취소 성공 {canceled.length}건{canceled.length > 0 ? `: ${canceled.join(', ')}` : ''}
                </p>
                <p className={result.failed.length > 0 ? 'danger-text' : ''}>취소 실패 {result.failed.length}건</p>
                {result.failed.length > 0 && (
                  <ul>
                    {result.failed.map((f) => (
                      <li key={f.orderId}>
                        {f.orderId ? `${f.symbol ?? ''} ${f.orderId}` : '주문 목록'}: {f.message}
                      </li>
                    ))}
                  </ul>
                )}
              </>
            )}
          </div>
        ) : (
          <>
            <p>켜면 TQQQ·QQQ·SQQQ 신규 주문이 모두 거부됩니다. 정정·취소는 계속 가능합니다.</p>
            <label className="check">
              <input type="checkbox" checked={cancelOpenOrders} onChange={(e) => setCancelOpenOrders(e.target.checked)} />
              세 종목 미체결 주문 일괄 취소
            </label>
            <ErrorText error={setKs.error} />
          </>
        )}
      </Modal>
    </div>
  );
}
