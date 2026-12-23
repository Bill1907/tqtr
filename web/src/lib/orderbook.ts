// Derives what the orderbook panel shows from a snapshot. Only received levels appear; nothing is filled in.

import type { Order, Orderbook, Side, Trade } from '../api/types';

export type BookLevel = {
  price: number;
  volume: number;
  /** Volume from the best price up to and including this level. */
  cumulative: number;
};

export type BookView = {
  /** Best price first, per order side: BUY = bids, SELL = asks. */
  levels: Record<Side, BookLevel[]>;
  /** Sum of the received levels only, not of the whole market. */
  totals: Record<Side, number>;
  /** Largest single level of either side, so bars of both sides share one scale. */
  maxVolume: number;
  /** Best ask − best bid; null unless both sides have a level. `rate` is relative to the mid price. */
  spread: { amount: number; rate: number } | null;
};

function bestFirst(raw: Orderbook['asks'], side: Side): BookLevel[] {
  let cumulative = 0;
  return raw
    .filter((l) => l.price > 0) // the server reports a level without a price as 0
    .sort((a, b) => (side === 'BUY' ? b.price - a.price : a.price - b.price))
    .map((l) => ({ price: l.price, volume: l.volume, cumulative: (cumulative += l.volume) }));
}

export function bookView(ob: Orderbook): BookView {
  const bids = bestFirst(ob.bids, 'BUY');
  const asks = bestFirst(ob.asks, 'SELL');
  let maxVolume = 0;
  for (const l of bids) if (l.volume > maxVolume) maxVolume = l.volume;
  for (const l of asks) if (l.volume > maxVolume) maxVolume = l.volume;
  const amount = bids.length > 0 && asks.length > 0 ? asks[0].price - bids[0].price : null;
  return {
    levels: { BUY: bids, SELL: asks },
    totals: { BUY: bids.at(-1)?.cumulative ?? 0, SELL: asks.at(-1)?.cumulative ?? 0 },
    maxVolume,
    spread: amount === null ? null : { amount, rate: amount / ((asks[0].price + bids[0].price) / 2) },
  };
}

/** Unfilled quantity of the open LIMIT orders by side and price. */
export function restingQuantities(orders: readonly Order[]): Record<Side, Map<number, number>> {
  const resting = { BUY: new Map<number, number>(), SELL: new Map<number, number>() };
  for (const o of orders) {
    const left = o.quantity - o.filledQuantity;
    if (o.orderType !== 'LIMIT' || o.price === null || left <= 0) continue;
    const side = resting[o.side];
    side.set(o.price, (side.get(o.price) ?? 0) + left);
  }
  return resting;
}

/**
 * Last price minus the different price traded before it; null while no such trade is known. Trades repeating the last
 * price keep the change, so the direction does not blink off between ticks. `trades` is newest first.
 */
export function lastChange(price: number, at: number | null, trades: readonly Trade[]): number | null {
  const before = trades.find((t) => t.price !== price && (at === null || t.time <= at));
  return before ? price - before.price : null;
}
