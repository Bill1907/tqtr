import { useState } from 'react';
import { useCancelOrder, useModifyOrder, useOrders } from '../../api/queries';
import type { Order } from '../../api/types';
import { ErrorText } from '../../components/ErrorText';
import { fmtKst, fmtPrice, fmtQty } from '../../lib/format';
import { priceInput, validatePrice } from '../../lib/orderRules';

function OpenOrderRow({ order }: { order: Order }) {
  const modify = useModifyOrder();
  const cancel = useCancelOrder();
  const [editing, setEditing] = useState(false);
  const [price, setPrice] = useState('');
  const priceError = editing ? validatePrice(price, 'LIMIT') : undefined;
  const busy = modify.isPending || cancel.isPending;

  const startEdit = () => {
    modify.reset();
    setPrice(order.price === null ? '' : priceInput(order.price));
    setEditing(true);
  };
  const submitEdit = () => {
    if (priceError) return;
    modify.mutate({ orderId: order.orderId, price: price.trim() }, { onSuccess: () => setEditing(false) });
  };

  return (
    <>
      <tr>
        <td className="muted">{fmtKst(order.orderedAt)}</td>
        <td>
          <strong>{order.symbol}</strong>
        </td>
        <td className={order.side === 'BUY' ? 'pos' : 'neg'}>{order.side === 'BUY' ? '매수' : '매도'}</td>
        <td>{order.orderType === 'LIMIT' ? '지정가' : '시장가'}</td>
        <td className="num">
          {editing ? (
            <input
              className="inline-input"
              inputMode="decimal"
              value={price}
              autoFocus
              onChange={(e) => setPrice(e.target.value)}
              onKeyDown={(e) => {
                if (e.key === 'Enter') submitEdit();
                if (e.key === 'Escape') setEditing(false);
              }}
            />
          ) : (
            fmtPrice(order.price)
          )}
        </td>
        <td className="num">{fmtQty(order.quantity)}</td>
        <td className="num">{fmtQty(order.filledQuantity)}</td>
        <td>{order.status}</td>
        <td className="actions">
          {editing ? (
            <>
              <button type="button" className="btn btn-sm" disabled={busy || !!priceError} onClick={submitEdit}>
                {modify.isPending ? '정정 중…' : '확인'}
              </button>
              <button type="button" className="btn btn-sm" disabled={busy} onClick={() => setEditing(false)}>
                닫기
              </button>
            </>
          ) : (
            order.orderType === 'LIMIT' && (
              <button type="button" className="btn btn-sm" disabled={busy} onClick={startEdit}>
                정정
              </button>
            )
          )}
          <button type="button" className="btn btn-sm btn-danger" disabled={busy} onClick={() => cancel.mutate(order.orderId)}>
            {cancel.isPending ? '취소 중…' : '취소'}
          </button>
        </td>
      </tr>
      {(priceError || modify.error || cancel.error) && (
        <tr className="row-error">
          <td colSpan={9}>
            {priceError && <div className="error-text">{priceError}</div>}
            <ErrorText error={modify.error} />
            <ErrorText error={cancel.error} />
          </td>
        </tr>
      )}
    </>
  );
}

export function OpenOrders() {
  const q = useOrders('OPEN');
  const orders = q.data?.orders ?? [];
  return (
    <div className="open-orders">
      <div className="panel-title">
        미체결 주문 <span className="muted">{q.data ? `${orders.length}건` : ''}</span>
        {q.isFetching && <span className="muted"> · 갱신 중…</span>}
      </div>
      <ErrorText error={q.error} />
      <div className="table-scroll">
        <table className="table">
          <thead>
            <tr>
              <th>주문 시각</th>
              <th>종목</th>
              <th>구분</th>
              <th>유형</th>
              <th className="num">가격</th>
              <th className="num">수량</th>
              <th className="num">체결</th>
              <th>상태</th>
              <th />
            </tr>
          </thead>
          <tbody>
            {orders.map((o) => (
              <OpenOrderRow key={o.orderId} order={o} />
            ))}
            {q.data && orders.length === 0 && (
              <tr>
                <td colSpan={9} className="muted center">
                  미체결 주문이 없습니다.
                </td>
              </tr>
            )}
          </tbody>
        </table>
      </div>
    </div>
  );
}
