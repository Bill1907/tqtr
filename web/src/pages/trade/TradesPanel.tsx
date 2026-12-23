import { useEffect } from 'react';
import { useRecentTrades } from '../../api/queries';
import { ErrorText } from '../../components/ErrorText';
import { fmtKstTime, fmtPrice, fmtQty } from '../../lib/format';
import type { Ticker } from '../../lib/symbols';
import { useHold } from '../../lib/useHold';
import { usePricePress, type PickPrice } from '../../lib/usePricePress';
import { seedTrades, useMarket } from '../../realtime/store';

type Props = { symbol: Ticker; onPickPrice: PickPrice };

export function TradesPanel({ symbol, onPickPrice }: Props) {
  const q = useRecentTrades(symbol);
  useEffect(() => {
    if (q.data) seedTrades(symbol, q.data.trades);
  }, [symbol, q.data]);
  const live = useMarket(symbol, (m) => m.trades);
  const { value: trades, behind, hold, release } = useHold(live);
  const press = usePricePress(onPickPrice);

  return (
    <div className="trades">
      <div className="panel-title panel-title-split">
        {symbol} 체결 {behind && <span className="muted">멈춤</span>}
      </div>
      {trades.length === 0 && (q.error ? <ErrorText error={q.error} /> : <div className="muted pad">체결 대기 중…</div>)}
      {trades.length > 0 && (
        <div className="trades-scroll">
          <table className="table compact">
            <thead>
              <tr>
                <th>시각</th>
                <th className="num">체결가</th>
                <th className="num">수량</th>
              </tr>
            </thead>
            <tbody onPointerMove={hold} onPointerDown={hold} onPointerLeave={release}>
              {trades.map((t, i) => {
                const prev = trades[i + 1];
                const dir = prev ? (t.price > prev.price ? 'pos' : t.price < prev.price ? 'neg' : '') : '';
                // Keyed by position: a press survives new trades only if its row stays the same element.
                return (
                  <tr key={i} {...press(t.price)} className="clickable">
                    <td className="muted">{fmtKstTime(t.time)}</td>
                    <td className={`num ${dir}`}>{fmtPrice(t.price)}</td>
                    <td className="num">{fmtQty(t.volume)}</td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        </div>
      )}
    </div>
  );
}
