import { memo, useEffect, useMemo, useState, type CSSProperties, type FocusEvent, type KeyboardEvent, type ReactNode } from 'react';
import { useOrderbook, useOrders } from '../../api/queries';
import type { Order, Orderbook, Side } from '../../api/types';
import { ErrorText } from '../../components/ErrorText';
import { fmtDuration, fmtKst, fmtKstDate, fmtKstTime, fmtPrice, fmtQty, fmtVolume, pnlClass, priceDigits } from '../../lib/format';
import { bookView, lastChange, restingQuantities, type BookLevel, type BookView } from '../../lib/orderbook';
import type { Ticker } from '../../lib/symbols';
import { useHold } from '../../lib/useHold';
import { usePricePress, type PickPrice } from '../../lib/usePricePress';
import { seedOrderbook, useMarket } from '../../realtime/store';

/** The table drops rows only after the book has stayed shallower for this long, so its height does not jump. */
const DEPTH_SETTLE_MS = 5000;
/** Data older than this shows its age. */
const STALE_MS = 60_000;

const SIDES = ['BUY', 'SELL'] as const;
const SIDE_LABEL: Record<Side, string> = { BUY: '매수', SELL: '매도' };
const SIDE_CLASS: Record<Side, string> = { BUY: 'bid', SELL: 'ask' };

const NO_BOOK: Orderbook = { time: null, asks: [], bids: [] };

type Slot = { side: Side; rank: number };

/**
 * Row count that sets the layout of the panel and its height. It grows at once with the book, shrinks only when the
 * lower depth lasts, and does neither while `keep` is set; levels beyond it are reached by scrolling.
 */
function useSettledRows(depth: number, keep: boolean): number {
  const [rows, setRows] = useState(depth);
  if (!keep && depth > rows) setRows(depth);
  useEffect(() => {
    if (keep || depth >= rows) return;
    const id = window.setTimeout(() => setRows(depth), DEPTH_SETTLE_MS);
    return () => window.clearTimeout(id);
  }, [depth, rows, keep]);
  return rows;
}

/** How long ago `time` was (`3분 전`) once that is over STALE_MS, otherwise null. */
function useStaleAge(time: number | null): string | null {
  const [now, setNow] = useState(Date.now);
  useEffect(() => {
    const id = window.setInterval(() => setNow(Date.now()), 5000);
    return () => window.clearInterval(id);
  }, []);
  return time === null || now - time < STALE_MS ? null : `${fmtDuration(now - time)} 전`;
}

function BookTime({ time }: { time: number | null }) {
  const age = useStaleAge(time);
  if (time === null) return <span className="muted">시각 정보 없음</span>;
  if (age === null) return <span className="muted">{fmtKstTime(time)}</span>;
  const when = fmtKstDate(time) === fmtKstDate(Date.now()) ? fmtKstTime(time) : fmtKst(time);
  return (
    <span className="book-stale">
      {when} · {age}
    </span>
  );
}

function LastPriceLabel({ symbol }: { symbol: Ticker }) {
  const known = useMarket(symbol, (m) => m.lastPrice) !== null;
  const at = useMarket(symbol, (m) => m.lastPriceAt);
  const age = useStaleAge(at);
  return (
    <span className="book-label">
      현재가
      {age !== null && <span className="book-stale"> · {age} 체결</span>}
      {known && at === null && ' · 시각 정보 없음'}
    </span>
  );
}

function LastPrice({ symbol, onPickPrice }: { symbol: Ticker; onPickPrice: PickPrice }) {
  const price = useMarket(symbol, (m) => m.lastPrice);
  const at = useMarket(symbol, (m) => m.lastPriceAt);
  const trades = useMarket(symbol, (m) => m.trades);
  const press = usePricePress(onPickPrice);
  if (price === null) return <span className="last-price muted">—</span>;

  const change = lastChange(price, at, trades);
  const size = change === null ? '' : Math.abs(change).toFixed(priceDigits(price));
  return (
    <button
      type="button"
      className={`last-price ${pnlClass(change)}`}
      title="누르면 주문 가격에 들어갑니다. 화살표는 바로 전에 체결된 다른 가격과의 차이입니다."
      aria-label={`현재가 ${fmtPrice(price)}${change === null ? '' : `, 직전보다 ${size} ${change > 0 ? '상승' : '하락'}`}`}
      {...press(price)}
    >
      {fmtPrice(price)}
      {change !== null && (
        <span className="last-change">
          {change > 0 ? '▲' : '▼'} {size}
        </span>
      )}
    </button>
  );
}

type LevelRowProps = {
  side: Side;
  rank: number;
  /** Null for a row kept only for its height. */
  price: number | null;
  volume: number;
  cumulative: number;
  /** Bar length, 0–1. */
  fill: number;
  /** My unfilled quantity at this price. */
  mine: number;
  isLast: boolean;
  isTabStop: boolean;
  /** Names the unit: the volume stands alone, without a column title. */
  withUnit: boolean;
  onPickPrice: PickPrice;
};

/** Memoized: most updates touch a few levels only. */
const LevelRow = memo(function LevelRow(props: LevelRowProps) {
  const { side, rank, price, volume, cumulative, fill, mine, isLast, isTabStop, withUnit, onPickPrice } = props;
  // Marks a volume change at the same price; a row that now shows another price has nothing to compare with.
  const [seen, setSeen] = useState({ price, volume, seq: 0, change: '' });
  if (seen.price !== price || seen.volume !== volume) {
    const change = seen.price !== price ? '' : volume > seen.volume ? 'more' : 'less';
    setSeen({ price, volume, seq: seen.seq + 1, change });
  }
  const press = usePricePress(onPickPrice);

  const label =
    price === null
      ? '받은 호가 없음'
      : `${SIDE_LABEL[side]} ${rank + 1}호가 ${fmtPrice(price)}, 잔량 ${fmtQty(volume)}, 누적 ${fmtQty(cumulative)}` +
        `${mine > 0 ? `, 내 주문 ${fmtQty(mine)}주` : ''}${isLast ? ', 현재가' : ''}`;
  return (
    <button
      type="button"
      className={`book-row${rank === 0 ? ' best' : ''}${mine > 0 ? ' has-mine' : ''}`}
      data-side={side}
      data-rank={rank}
      tabIndex={isTabStop ? 0 : -1}
      aria-disabled={price === null}
      aria-label={label}
      title={mine > 0 ? `내 미체결 ${SIDE_LABEL[side]} ${fmtQty(mine)}주` : undefined}
      {...press(price)}
    >
      {price !== null && (
        <>
          <span className="bar" style={{ transform: `scaleX(${fill})` }} />
          <span className={`price${isLast ? ' is-last' : ''}`}>{fmtPrice(price)}</span>
          {/* A new key restarts the animation. */}
          <span key={seen.seq} className={`vol ${seen.change}`}>
            {fmtVolume(volume)}
            {withUnit && '주'}
          </span>
          <span className="cum">{fmtVolume(cumulative)}</span>
          {mine > 0 && <span className="mine">{fmtVolume(mine)}</span>}
        </>
      )}
    </button>
  );
});

type BookSideProps = {
  side: Side;
  levels: BookLevel[];
  rows: number;
  maxVolume: number;
  mine: Map<number, number>;
  lastPrice: number | null;
  /** Rank of the row in the tab order, if it is on this side. */
  tabStop: number | null;
  withUnit: boolean;
  onPickPrice: PickPrice;
};

function BookSide({ side, levels, rows, maxVolume, mine, lastPrice, tabStop, withUnit, onPickPrice }: BookSideProps) {
  if (levels.length === 0) {
    return <div className={`book-side ${SIDE_CLASS[side]} book-none muted`}>{SIDE_LABEL[side]} 호가 없음</div>;
  }
  return (
    <div className={`book-side ${SIDE_CLASS[side]}`}>
      {/* Keyed by position: a level that moves changes the text of the rows, never the rows themselves. */}
      {Array.from({ length: rows }, (_, rank) => {
        const l = levels.at(rank);
        return (
          <LevelRow
            key={rank}
            side={side}
            rank={rank}
            price={l?.price ?? null}
            volume={l?.volume ?? 0}
            cumulative={l?.cumulative ?? 0}
            fill={l && maxVolume > 0 ? l.volume / maxVolume : 0}
            mine={l ? (mine.get(l.price) ?? 0) : 0}
            isLast={l !== undefined && l.price === lastPrice}
            isTabStop={rank === tabStop}
            withUnit={withUnit}
            onPickPrice={onPickPrice}
          />
        );
      })}
    </div>
  );
}

/** Stands in for the totals, which would repeat the only volume there is. */
function topOnlyNote(depth: number): string {
  if (depth === 0) return '';
  return depth === 1 ? '최우선 호가만 받음' : `${depth}단계 받음 · 포인터가 나가면 펼쳐짐`;
}

type BookTotalsProps = { view: BookView; received: boolean; topOnly: boolean; depth: number };

function BookTotals({ view, received, topOnly, depth }: BookTotalsProps) {
  const { BUY, SELL } = view.totals;
  const comparable = view.levels.BUY.length > 0 && view.levels.SELL.length > 0 && BUY + SELL > 0;
  const bidPct = comparable ? ((BUY / (BUY + SELL)) * 100).toFixed(1) : null;
  const askPct = bidPct === null ? null : (100 - Number(bidPct)).toFixed(1);
  return (
    <div className="book-totals" title="토스에서 받은 단계의 잔량으로만 계산합니다. 시장 전체 잔량이 아닙니다.">
      {topOnly ? (
        <div className="book-note muted">{topOnlyNote(depth)}</div>
      ) : (
        SIDES.map((side) => {
          const count = view.levels[side].length;
          return (
            <div key={side} className={`book-total ${SIDE_CLASS[side]}`}>
              <span className="muted">
                {SIDE_LABEL[side]} {count > 0 ? `${count}단계 합` : received ? '없음' : ''}
              </span>
              {count > 0 && <strong>{fmtVolume(view.totals[side])}</strong>}
            </div>
          );
        })
      )}
      <div className="book-ratio">
        <span className="pos">{bidPct === null ? '—' : `${bidPct}%`}</span>
        <span className="track">
          {comparable && (
            <>
              <i className="bid" style={{ flexGrow: BUY }} />
              <i className="ask" style={{ flexGrow: SELL }} />
            </>
          )}
        </span>
        <span className="neg">{askPct === null ? '—' : `${askPct}%`}</span>
      </div>
    </div>
  );
}

type MyOrdersProps = {
  view: BookView;
  resting: Record<Side, Map<number, number>>;
  orders: Order[] | undefined;
  failed: boolean;
  topOnly: boolean;
};

/** Whether my open orders are known, and those whose price has no row. Always one line, so nothing below it moves. */
function MyOrders({ view, resting, orders, failed, topOnly }: MyOrdersProps) {
  const off = SIDES.map((side) => {
    const missing = [...resting[side]].filter(([price]) => !view.levels[side].some((l) => l.price === price));
    if (missing.length === 0) return null;
    missing.sort(([a], [b]) => (side === 'BUY' ? b - a : a - b)); // nearest to the market first
    return `${SIDE_LABEL[side]} ${missing.map(([price, quantity]) => `${fmtPrice(price)} ${fmtQty(quantity)}주`).join(', ')}`;
  })
    .filter((s) => s !== null)
    .join(' · ');

  let text: ReactNode;
  if (failed) text = <span className="danger-text">{orders ? '새로 확인하지 못함, 이전 목록 표시 중' : '확인하지 못함'}</span>;
  else if (!orders) text = '확인 중…';
  else if (off) text = `${topOnly ? '위에' : '표에'} 없음: ${off}`;
  else if (resting.BUY.size + resting.SELL.size === 0) text = '미체결 지정가 없음';
  else text = `모두 ${topOnly ? '위에' : '위 표에'} 표시됨`;
  return (
    <div className="book-off" title={off || undefined}>
      <span className="mine">내 주문</span> {text}
    </div>
  );
}

type Props = {
  symbol: Ticker;
  onPickPrice: PickPrice;
  /** The panel must not change its layout or height now. */
  keepLayout: boolean;
};

export function OrderbookPanel({ symbol, onPickPrice, keepLayout }: Props) {
  const q = useOrderbook(symbol);
  useEffect(() => {
    if (q.data) seedOrderbook(symbol, q.data);
  }, [symbol, q.data]);
  const live = useMarket(symbol, (m) => m.orderbook);
  const lastPrice = useMarket(symbol, (m) => m.lastPrice);
  const { value: ob, behind, hold, release } = useHold(live);
  const view = useMemo(() => bookView(ob ?? NO_BOOK), [ob]);

  const ordersQ = useOrders('OPEN');
  const orders = useMemo(() => ordersQ.data?.orders.filter((o) => o.symbol === symbol), [ordersQ.data, symbol]);
  const resting = useMemo(() => restingQuantities(orders ?? []), [orders]);

  const loadError = ob ? null : q.error;
  const depth = Math.max(view.levels.BUY.length, view.levels.SELL.length);
  const rows = useSettledRows(Math.max(depth, 1), keepLayout);
  // A single level per side is a comparison of two quotes, not a table. Toss sends no more than that in the premarket.
  const topOnly = rows === 1;

  // One tab stop for the whole table; arrow keys move inside it.
  const [active, setActive] = useState<Slot>({ side: 'BUY', rank: 0 });
  const onFocus = (e: FocusEvent<HTMLElement>) => {
    const { side, rank } = e.target.dataset;
    if ((side !== 'BUY' && side !== 'SELL') || rank === undefined) return;
    hold();
    setActive({ side, rank: Number(rank) });
  };

  const tabSide = view.levels[active.side].length > 0 ? active.side : active.side === 'BUY' ? 'SELL' : 'BUY';
  const tabRank = Math.max(0, Math.min(active.rank, view.levels[tabSide].length - 1));

  const onKeyDown = (e: KeyboardEvent<HTMLElement>) => {
    hold();
    let side: Side = tabSide;
    let rank = tabRank;
    if (e.key === 'ArrowUp') rank -= 1;
    else if (e.key === 'ArrowDown') rank += 1;
    else if (e.key === 'ArrowLeft') side = 'BUY';
    else if (e.key === 'ArrowRight') side = 'SELL';
    else if (e.key === 'Home') rank = 0;
    else if (e.key === 'End') rank = Infinity;
    else return;
    e.preventDefault();
    const count = view.levels[side].length;
    if (count === 0) return;
    rank = Math.max(0, Math.min(rank, count - 1));
    e.currentTarget.querySelector<HTMLElement>(`[data-side="${side}"][data-rank="${rank}"]`)?.focus();
  };

  return (
    <div className={`orderbook${topOnly ? ' top-only' : ''}`}>
      <div className="panel-title panel-title-split">
        {symbol} 호가
        <span className="book-time">
          {behind && (
            <span className="book-held" title="고르는 동안 최대 3초 멈춥니다. 시각은 지금 보이는 호가의 시각입니다.">
              멈춤
            </span>
          )}
          {ob && <BookTime time={ob.time} />}
        </span>
      </div>

      <div className="book-summary">
        <LastPriceLabel symbol={symbol} />
        <span className="book-label">스프레드</span>
        <LastPrice symbol={symbol} onPickPrice={onPickPrice} />
        <span className="book-spread">
          {view.spread ? (
            <>
              {view.spread.amount.toFixed(priceDigits(view.levels.SELL[0].price))}
              <span className="muted"> {(view.spread.rate * 100).toFixed(3)}%</span>
            </>
          ) : (
            <span className="muted">—</span>
          )}
        </span>
      </div>

      <div className="book-head" aria-hidden="true">
        {SIDES.map((side) => (
          <div key={side} className={`book-cols ${SIDE_CLASS[side]}`}>
            <span className="price">
              {topOnly && '최우선 '}
              {SIDE_LABEL[side]}
            </span>
            {!topOnly && (
              <>
                <span className="vol">잔량</span>
                <span className="cum">누적</span>
              </>
            )}
          </div>
        ))}
      </div>
      <div
        className="book-ladder"
        style={{ '--rows': rows } as CSSProperties}
        role="group"
        aria-label="호가표. 방향키로 옮기고 Enter를 누르면 주문 가격에 들어갑니다."
        onPointerMove={hold}
        onPointerDown={hold}
        onPointerLeave={release}
        onFocus={onFocus}
        onKeyDown={onKeyDown}
      >
        {depth === 0 ? (
          <div className="book-none book-message muted">
            {loadError ? <ErrorText error={loadError} /> : ob ? '받은 호가가 없습니다.' : '불러오는 중…'}
          </div>
        ) : (
          SIDES.map((side) => (
            <BookSide
              key={side}
              side={side}
              levels={view.levels[side]}
              rows={Math.max(rows, depth)}
              maxVolume={view.maxVolume}
              mine={resting[side]}
              lastPrice={lastPrice}
              tabStop={tabSide === side ? tabRank : null}
              withUnit={topOnly}
              onPickPrice={onPickPrice}
            />
          ))
        )}
      </div>
      <BookTotals view={view} received={ob !== null} topOnly={topOnly} depth={depth} />
      <MyOrders view={view} resting={resting} orders={orders} failed={ordersQ.isError} topOnly={topOnly} />
    </div>
  );
}
