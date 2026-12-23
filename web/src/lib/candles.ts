import type { Candle, Trade } from '../api/types';

export type ChartInterval = '1m' | '5m' | '1h' | '1d';

export type IntervalSpec = {
  label: string;
  /** Bars per request. The server may send fewer: it stops after a few pages of Toss. */
  page: number;
  seconds: number;
};

export const INTERVALS: Record<ChartInterval, IntervalSpec> = {
  '1m': { label: '1분', page: 390, seconds: 60 },
  '5m': { label: '5분', page: 160, seconds: 300 },
  '1h': { label: '1시간', page: 200, seconds: 3600 },
  '1d': { label: '1일', page: 390, seconds: 86400 },
};

export const INTERVAL_ORDER: readonly ChartInterval[] = ['1m', '5m', '1h', '1d'];

/**
 * Merges a live trade (time in epoch ms) into `candles` in place: extends the last bar, or appends a new bar when the
 * trade crosses into a later bucket. Buckets are aligned to the last bar so server-defined bar starts (e.g. daily bars)
 * are respected. Returns the bar that changed, or null when the trade is older than the last bar.
 */
export function mergeTrade(candles: Candle[], trade: Trade, seconds: number): Candle | null {
  const t = Math.floor(trade.time / 1000);
  const last = candles[candles.length - 1];
  if (!last) {
    const bar = { time: Math.floor(t / seconds) * seconds, open: trade.price, high: trade.price, low: trade.price, close: trade.price, volume: trade.volume };
    candles.push(bar);
    return bar;
  }
  if (t < last.time) return null;
  const bucket = last.time + Math.floor((t - last.time) / seconds) * seconds;
  if (bucket === last.time) {
    if (trade.price > last.high) last.high = trade.price;
    if (trade.price < last.low) last.low = trade.price;
    last.close = trade.price;
    last.volume += trade.volume;
    return last;
  }
  const bar = { time: bucket, open: trade.price, high: trade.price, low: trade.price, close: trade.price, volume: trade.volume };
  candles.push(bar);
  return bar;
}

