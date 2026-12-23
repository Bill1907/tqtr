import { useCallback, useEffect, useState } from 'react';
import { usePrice, useSharedPlaceOrder } from '../../api/queries';
import type { ChartInterval } from '../../lib/candles';
import type { Ticker } from '../../lib/symbols';
import { seedPrice, useRealtime, viewSymbol } from '../../realtime/store';
import { ChartPanel } from './ChartPanel';
import { KillSwitchControl } from './KillSwitchControl';
import { OpenOrders } from './OpenOrders';
import { OrderbookPanel } from './OrderbookPanel';
import { OrderPanel, type PickedPrice } from './OrderPanel';
import { SymbolTabs } from './SymbolTabs';
import { TradesPanel } from './TradesPanel';

/** The click of a press comes after its pointerup; the layout waits for it. */
const CLICK_SETTLE_MS = 100;

/**
 * The orderbook with the trade list below it. A book that gains or loses rows changes its layout and moves everything
 * underneath, so it keeps the layout while the pointer is over either of them or anything on the page is being pressed.
 */
function MarketColumn({ symbol, onPickPrice }: { symbol: Ticker; onPickPrice: (price: number) => void }) {
  const [over, setOver] = useState(false);
  const [pressing, setPressing] = useState(false);
  useEffect(() => {
    let settle = 0;
    const down = () => {
      window.clearTimeout(settle);
      setPressing(true);
    };
    const up = () => {
      window.clearTimeout(settle);
      settle = window.setTimeout(() => setPressing(false), CLICK_SETTLE_MS);
    };
    window.addEventListener('pointerdown', down, true);
    window.addEventListener('pointerup', up, true);
    window.addEventListener('pointercancel', up, true);
    return () => {
      window.clearTimeout(settle);
      window.removeEventListener('pointerdown', down, true);
      window.removeEventListener('pointerup', up, true);
      window.removeEventListener('pointercancel', up, true);
    };
  }, []);

  return (
    <div className="area-market" onPointerEnter={() => setOver(true)} onPointerLeave={() => setOver(false)}>
      <section className="panel area-book">
        <OrderbookPanel symbol={symbol} onPickPrice={onPickPrice} keepLayout={over || pressing} />
      </section>
      <section className="panel area-trades">
        <TradesPanel symbol={symbol} onPickPrice={onPickPrice} />
      </section>
    </div>
  );
}

export function TradePage() {
  const symbol = useRealtime((s) => s.symbol);
  const [chartInterval, setChartInterval] = useState<ChartInterval>('1m');
  const [picked, setPicked] = useState<PickedPrice | null>(null);
  const pickPrice = useCallback((price: number) => setPicked((p) => ({ symbol, price, seq: (p?.seq ?? 0) + 1 })), [symbol]);
  // Outlives the order panel: the answer to an order that was sent before a symbol change still has to be seen.
  const placeOrder = useSharedPlaceOrder();

  const changeSymbol = (next: Ticker) => {
    if (next === symbol) return;
    setPicked(null);
    if (!placeOrder.isPending) placeOrder.reset();
    viewSymbol(next);
  };

  const price = usePrice(symbol);
  useEffect(() => {
    if (price.data) seedPrice(symbol, price.data.lastPrice, price.data.time);
  }, [symbol, price.data]);

  // Panels about one symbol are keyed by it: none keeps an entry, an open dialog, a press or a late answer of the
  // previous one.
  return (
    <div className="trade-grid">
      <section className="panel area-chart">
        <SymbolTabs symbol={symbol} onChange={changeSymbol} />
        <ChartPanel key={symbol} symbol={symbol} interval={chartInterval} onIntervalChange={setChartInterval} />
      </section>
      <MarketColumn key={symbol} symbol={symbol} onPickPrice={pickPrice} />
      <div className="area-order">
        <OrderPanel key={symbol} symbol={symbol} picked={picked} placeOrder={placeOrder} />
        <KillSwitchControl />
      </div>
      <section className="panel area-open">
        <OpenOrders />
      </section>
    </div>
  );
}
