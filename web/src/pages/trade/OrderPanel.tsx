import { useEffect, useState } from 'react';
import { useForm, useStore } from '@tanstack/react-form';
import { useBuyingPower, useHoldings, useKillSwitch, useMe, type PlaceOrderMutation } from '../../api/queries';
import type { OrderType, PlaceOrderRequest, Side } from '../../api/types';
import { ErrorText } from '../../components/ErrorText';
import { Modal } from '../../components/Modal';
import { fmtKst, fmtPrice, fmtQty, fmtUsd } from '../../lib/format';
import { priceInput, validatePrice, validateQuantity } from '../../lib/orderRules';
import {
  findSent,
  isRepeatable,
  mayHaveBeenAccepted,
  orderLookedUp,
  requestFor,
  useUnknownOrders,
  type SentOrder,
} from '../../lib/sentOrders';
import type { Ticker } from '../../lib/symbols';
import { useMarket } from '../../realtime/store';

type OrderFormValues = { side: Side; orderType: OrderType; quantity: string; price: string };
type OrderDraft = Omit<PlaceOrderRequest, 'clientOrderId'>;

const DEFAULTS: OrderFormValues = { side: 'BUY', orderType: 'LIMIT', quantity: '', price: '' };
const SIDE_LABEL: Record<Side, string> = { BUY: '매수', SELL: '매도' };
const TYPE_LABEL: Record<OrderType, string> = { LIMIT: '지정가', MARKET: '시장가' };

function firstError(errors: readonly unknown[]): string | null {
  const e = errors.find(Boolean);
  return e === undefined ? null : String(e);
}

/** The order without its symbol: `매수 지정가 10주 @ $50.00`. */
function describe(d: OrderDraft): string {
  const price = d.orderType === 'LIMIT' ? ` @ $${d.price}` : '';
  return `${SIDE_LABEL[d.side]} ${TYPE_LABEL[d.orderType]} ${d.quantity}주${price}`;
}

/** What became of the order sent last. Names its symbol: it may have been sent before the symbol was changed. */
function OrderOutcome({ placeOrder }: { placeOrder: PlaceOrderMutation }) {
  const { variables, data, error, isPending } = placeOrder;
  // Without a certain answer it is one of the UnknownOrders.
  if (!variables || (error && mayHaveBeenAccepted(error))) return null;
  return (
    <div className="order-outcome" aria-live="polite">
      <strong>{variables.symbol}</strong> {describe(variables)}
      {isPending && <div className="muted">주문 중…</div>}
      {data && <div className="ok-text">접수됨 · 주문번호 {data.orderId}</div>}
      {error && <div className="error-text">이 요청은 접수되지 않았습니다.</div>}
      <ErrorText error={error} />
    </div>
  );
}

/** Orders that may have been accepted although no answer says so. They stay, whatever symbol is on screen. */
function UnknownOrders({ orders }: { orders: readonly SentOrder[] }) {
  return orders.map((o) => (
    <div key={o.request.clientOrderId} className="unknown-order" role="alert">
      <div>
        <strong>결과를 모르는 주문</strong> <span className="muted">처음 보낸 때 {fmtKst(o.sentAt)}</span>
      </div>
      <div>
        <span className="order-symbol">{o.request.symbol}</span> {describe(o.request)}
      </div>
      <div>접수됐을 수 있습니다. 미체결 주문과 체결을 확인해 주세요.</div>
      <div className="muted small">{o.problem}</div>
      <div className="small">
        {isRepeatable(o)
          ? '같은 내용으로 다시 주문하면 같은 주문 ID로 보내므로 두 번 접수되지 않습니다. 같은 주문을 하나 더 내려면 먼저 ‘확인했음’을 누르세요.'
          : '보낸 지 오래되어, 같은 내용으로 다시 주문하면 두 번 접수될 수 있습니다.'}
      </div>
      <button type="button" className="btn btn-sm" onClick={() => orderLookedUp(o)}>
        확인했음
      </button>
    </div>
  ));
}

/** In the confirmation of an order whose content is that of an unknown one. */
function RepetitionNote({ earlier }: { earlier: SentOrder }) {
  if (isRepeatable(earlier)) {
    return <p className="note">결과를 모르는 같은 주문을 같은 주문 ID로 다시 보냅니다. 이미 접수됐어도 두 번 접수되지 않습니다.</p>;
  }
  return (
    <p className="danger-text">
      {fmtKst(earlier.sentAt)}에 처음 보낸 같은 주문이 접수됐을 수 있습니다. 지금 보내면 새 주문이 되어 <strong>두 번 접수될 수
      있습니다</strong>. 미체결 주문과 체결을 먼저 확인해 주세요.
    </p>
  );
}

/** A price pressed in the orderbook or trade list of `symbol`. */
export type PickedPrice = { symbol: Ticker; price: number; seq: number };

type Props = {
  /** The symbol on screen, which is what gets ordered. Must not change: entries belong to one symbol. */
  symbol: Ticker;
  picked: PickedPrice | null;
  placeOrder: PlaceOrderMutation;
};

export function OrderPanel({ symbol, picked, placeOrder }: Props) {
  const me = useMe();
  const ks = useKillSwitch();
  const buyingPower = useBuyingPower();
  const holdings = useHoldings();
  const lastPrice = useMarket(symbol, (m) => m.lastPrice);

  const unknownOrders = useUnknownOrders();

  const [confirming, setConfirming] = useState<OrderDraft | null>(null);
  const earlier = confirming ? findSent(confirming) : undefined;

  const killSwitchActive = ks.data?.active ?? me.data?.killSwitch.active ?? false;
  const confirmOrders = me.data?.settings.confirmOrders ?? true;

  const send = (draft: OrderDraft) => {
    placeOrder.mutate(requestFor(draft), { onSuccess: () => form.resetField('quantity') });
  };

  const form = useForm({
    defaultValues: DEFAULTS,
    onSubmit: ({ value }) => {
      const draft: OrderDraft = {
        symbol,
        side: value.side,
        orderType: value.orderType,
        quantity: value.quantity.trim(),
        ...(value.orderType === 'LIMIT' ? { price: value.price.trim() } : {}),
      };
      const sent = findSent(draft);
      if (confirmOrders || (sent && !isRepeatable(sent))) setConfirming(draft);
      else send(draft);
    },
  });

  const side = useStore(form.store, (s) => s.values.side);
  const orderType = useStore(form.store, (s) => s.values.orderType);
  const quantity = useStore(form.store, (s) => s.values.quantity);
  const price = useStore(form.store, (s) => s.values.price);

  // Orderbook / trade clicks fill the price (and switch to LIMIT).
  useEffect(() => {
    if (picked?.symbol !== symbol) return;
    form.setFieldValue('orderType', 'LIMIT');
    form.setFieldValue('price', priceInput(picked.price));
  }, [picked, symbol, form]);

  const qtyNum = Number(quantity);
  const unitPrice = orderType === 'LIMIT' ? Number(price) : lastPrice;
  const estimate = qtyNum > 0 && unitPrice !== null && unitPrice > 0 ? qtyNum * unitPrice : null;
  const holdingQty = holdings.data?.positions.find((p) => p.symbol === symbol)?.quantity ?? 0;

  return (
    <div className="order-panel panel">
      <div className="panel-title">
        <span className="order-symbol">{symbol}</span> 주문
      </div>
      <form
        onSubmit={(e) => {
          e.preventDefault();
          void form.handleSubmit();
        }}
      >
        <form.Field name="side">
          {(field) => (
            <div className="side-tabs">
              {(['BUY', 'SELL'] as const).map((s) => (
                <button
                  key={s}
                  type="button"
                  className={field.state.value === s ? `active ${s.toLowerCase()}` : ''}
                  onClick={() => field.handleChange(s)}
                >
                  {SIDE_LABEL[s]}
                </button>
              ))}
            </div>
          )}
        </form.Field>

        <form.Field name="orderType">
          {(field) => (
            <div className="seg full">
              {(['LIMIT', 'MARKET'] as const).map((t) => (
                <button key={t} type="button" className={field.state.value === t ? 'active' : ''} onClick={() => field.handleChange(t)}>
                  {TYPE_LABEL[t]}
                </button>
              ))}
            </div>
          )}
        </form.Field>

        <form.Field
          name="price"
          validators={{
            onChangeListenTo: ['orderType'],
            onChange: ({ value, fieldApi }) => validatePrice(value, fieldApi.form.getFieldValue('orderType')),
          }}
        >
          {(field) => (
            <label className="field">
              <span>가격 (USD)</span>
              <input
                inputMode="decimal"
                autoComplete="off"
                disabled={orderType === 'MARKET'}
                placeholder={orderType === 'MARKET' ? '시장가' : '0.00'}
                value={orderType === 'MARKET' ? '' : field.state.value}
                onChange={(e) => field.handleChange(e.target.value)}
                onBlur={field.handleBlur}
              />
              {field.state.meta.isTouched && orderType === 'LIMIT' && firstError(field.state.meta.errors) && (
                <em className="field-error">{firstError(field.state.meta.errors)}</em>
              )}
            </label>
          )}
        </form.Field>

        <form.Field
          name="quantity"
          validators={{
            onChangeListenTo: ['side', 'orderType'],
            onChange: ({ value, fieldApi }) =>
              validateQuantity(value, fieldApi.form.getFieldValue('side'), fieldApi.form.getFieldValue('orderType')),
          }}
        >
          {(field) => (
            <label className="field">
              <span>
                수량 (주)
                {side === 'SELL' && holdingQty > 0 && (
                  <button type="button" className="link-btn" onClick={() => field.handleChange(String(holdingQty))}>
                    전량
                  </button>
                )}
              </span>
              <input
                inputMode="decimal"
                autoComplete="off"
                placeholder={side === 'SELL' && orderType === 'MARKET' ? '소수 가능' : '정수'}
                value={field.state.value}
                onChange={(e) => field.handleChange(e.target.value)}
                onBlur={field.handleBlur}
              />
              {field.state.meta.isTouched && firstError(field.state.meta.errors) && (
                <em className="field-error">{firstError(field.state.meta.errors)}</em>
              )}
            </label>
          )}
        </form.Field>

        <dl className="kv">
          <dt>매수 가능</dt>
          <dd>{buyingPower.data ? fmtUsd(buyingPower.data.cashBuyingPower) : buyingPower.isError ? '오류' : '…'}</dd>
          <dt>보유 수량</dt>
          <dd>{holdings.data ? `${fmtQty(holdingQty)}주` : holdings.isError ? '오류' : '…'}</dd>
          <dt>예상 금액</dt>
          <dd>
            {estimate === null ? '—' : `${orderType === 'MARKET' ? '약 ' : ''}${fmtUsd(estimate)}`}
            {orderType === 'MARKET' && lastPrice !== null && <span className="muted"> (현재가 {fmtPrice(lastPrice)})</span>}
          </dd>
        </dl>

        <form.Subscribe selector={(s) => s.canSubmit}>
          {(canSubmit) => (
            <button
              type="submit"
              className={`btn btn-block order-submit ${side === 'BUY' ? 'btn-buy' : 'btn-sell'}`}
              disabled={!canSubmit || placeOrder.isPending || killSwitchActive}
            >
              {killSwitchActive ? (
                '킬스위치 작동 중 — 주문 차단'
              ) : placeOrder.isPending ? (
                '주문 중…'
              ) : (
                <>
                  <span className="order-symbol">{symbol}</span> {SIDE_LABEL[side]} 주문
                </>
              )}
            </button>
          )}
        </form.Subscribe>

        <OrderOutcome placeOrder={placeOrder} />
      </form>
      <UnknownOrders orders={unknownOrders} />

      <Modal
        open={confirming !== null}
        title="주문 확인"
        onClose={() => setConfirming(null)}
        actions={
          <>
            <button type="button" className="btn" onClick={() => setConfirming(null)}>
              취소
            </button>
            <button
              type="button"
              className={`btn ${confirming?.side === 'SELL' ? 'btn-sell' : 'btn-buy'}`}
              autoFocus
              onClick={() => {
                if (confirming) send(confirming);
                setConfirming(null);
              }}
            >
              {confirming ? `${confirming.symbol} ${SIDE_LABEL[confirming.side]} 주문` : '확인'}
            </button>
          </>
        }
      >
        {confirming && (
          <>
            <p className="confirm-line">
              <span className="confirm-symbol">{confirming.symbol}</span>
              <span className={confirming.side === 'BUY' ? 'pos' : 'neg'}>{describe(confirming)}</span>
            </p>
            {estimate !== null && (
              <p className="muted">
                예상 금액 {confirming.orderType === 'MARKET' ? '약 ' : ''}
                {fmtUsd(estimate)}
              </p>
            )}
            {earlier && <RepetitionNote earlier={earlier} />}
            {confirmOrders && <p className="muted small">설정에서 주문 확인 창을 끌 수 있습니다.</p>}
          </>
        )}
      </Modal>
    </div>
  );
}
