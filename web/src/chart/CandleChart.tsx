import { useEffect, useRef } from 'react';
import type { ChartInterval } from '../lib/candles';
import type { Ticker } from '../lib/symbols';
import { createChart } from './klinechart';
import { INDICATORS, SUB_PANE_HEIGHT, type CandleFeed, type ChartAdapter, type IndicatorName } from './types';

/** Height that always stays for the candles and the time axis, however many indicator panes are open. */
const MIN_CANDLE_HEIGHT = 280;

type Props = {
  symbol: Ticker;
  feed: CandleFeed;
  interval: ChartInterval;
  indicators: readonly IndicatorName[];
  /** Receives the adapter after mount and null before it is destroyed. */
  onReady: (adapter: ChartAdapter | null) => void;
};

/** Owns one ChartAdapter per symbol and `feed`; callers drive markers and drawings through the adapter. */
export function CandleChart({ symbol, feed, interval, indicators, onReady }: Props) {
  const containerRef = useRef<HTMLDivElement>(null);
  const adapterRef = useRef<ChartAdapter | null>(null);
  const intervalRef = useRef(interval);
  intervalRef.current = interval;
  const onReadyRef = useRef(onReady);
  onReadyRef.current = onReady;

  useEffect(() => {
    const el = containerRef.current;
    if (!el) return;
    const adapter = createChart(el, feed, symbol, intervalRef.current);
    adapterRef.current = adapter;
    const ro = new ResizeObserver(() => adapter.resize());
    ro.observe(el);
    onReadyRef.current(adapter);
    return () => {
      ro.disconnect();
      onReadyRef.current(null);
      adapterRef.current = null;
      adapter.destroy();
    };
  }, [symbol, feed]);

  useEffect(() => {
    adapterRef.current?.setInterval(interval);
  }, [interval]);

  useEffect(() => {
    adapterRef.current?.setIndicators(indicators);
  }, [symbol, feed, indicators]);

  const subPanes = INDICATORS.filter((i) => i.subPane && indicators.includes(i.name)).length;
  return (
    <div ref={containerRef} className="chart-canvas" style={{ minHeight: MIN_CANDLE_HEIGHT + subPanes * SUB_PANE_HEIGHT }} />
  );
}
