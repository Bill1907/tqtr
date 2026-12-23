// Live market data store fed by one shared EventSource (DESIGN.md §3, §5).
// Ticks are LOSSY and frequent, so they live here instead of the Query cache; React subscribers are notified at most
// once per animation frame. Rare, consistency-critical events (order/fill/killswitch) invalidate Query keys instead.

import { useSyncExternalStore } from 'react';
import type { QueryClient } from '@tanstack/react-query';
import { apiUrl } from '../api/client';
import { applyKillSwitch, invalidateTradingState, queryKeys } from '../api/queries';
import type { KillSwitch, Orderbook, StreamStatus, Trade } from '../api/types';
import { DEFAULT_SYMBOL, rememberSymbol, rememberedSymbol, type Ticker } from '../lib/symbols';

export const MAX_TRADES = 50;

/** State of the browser ↔ server SSE connection (the Toss WS state is `toss`). */
export type SseState = 'connecting' | 'open' | 'reconnecting';

/** Live data of one symbol. */
export type Market = {
  orderbook: Orderbook | null;
  /** Newest first, at most MAX_TRADES. */
  trades: readonly Trade[];
  lastPrice: number | null;
  lastPriceAt: number | null;
};

export type RealtimeState = {
  sse: SseState;
  /** Toss WS status pushed by the server; null until the first `status` event. */
  toss: StreamStatus | null;
  /** The symbol on screen. Only its data is streamed and kept. */
  symbol: Ticker;
  market: Market;
};

const NO_DATA: Market = { orderbook: null, trades: [], lastPrice: null, lastPriceAt: null };

let state: RealtimeState = { sse: 'connecting', toss: null, symbol: rememberedSymbol(), market: NO_DATA };

// Pending changes applied on the next frame. The market ones are all about `state.symbol`.
let pendingTrades: Trade[] = []; // oldest first
let pendingOrderbook: Orderbook | null = null;
let pendingMarket: Partial<Market> | null = null;
let pendingPatch: Partial<Pick<RealtimeState, 'sse' | 'toss'>> | null = null;
let frame = 0;

const listeners = new Set<() => void>();
const tradeListeners = new Set<{ symbol: Ticker; onTrade: (t: Trade) => void }>();

function setState(next: RealtimeState): void {
  state = next;
  for (const l of listeners) l();
}

function flush(): void {
  frame = 0;
  let next = state;
  if (pendingPatch) {
    next = { ...next, ...pendingPatch };
    pendingPatch = null;
  }
  let market = next.market;
  if (pendingMarket) {
    market = { ...market, ...pendingMarket };
    pendingMarket = null;
  }
  if (pendingOrderbook) {
    market = { ...market, orderbook: pendingOrderbook };
    pendingOrderbook = null;
  }
  if (pendingTrades.length > 0) {
    const fresh = pendingTrades.reverse(); // newest first
    pendingTrades = [];
    const trades = fresh.length >= MAX_TRADES ? fresh.slice(0, MAX_TRADES) : fresh.concat(market.trades.slice(0, MAX_TRADES - fresh.length));
    const newest = fresh[0];
    market = { ...market, trades, lastPrice: newest.price, lastPriceAt: newest.time };
  }
  if (market !== next.market) next = { ...next, market };
  if (next !== state) setState(next);
}

function schedule(): void {
  if (frame === 0) frame = requestAnimationFrame(flush);
}

function patch(p: Partial<Pick<RealtimeState, 'sse' | 'toss'>>): void {
  pendingPatch = pendingPatch ? { ...pendingPatch, ...p } : p;
  schedule();
}

function patchMarket(p: Partial<Market>): void {
  pendingMarket = pendingMarket ? { ...pendingMarket, ...p } : p;
  schedule();
}

export function subscribe(listener: () => void): () => void {
  listeners.add(listener);
  return () => listeners.delete(listener);
}

export function getState(): RealtimeState {
  return state;
}

/** Selector must return a value that is stable between store updates (e.g. a field of the state). */
export function useRealtime<T>(selector: (s: RealtimeState) => T): T {
  return useSyncExternalStore(subscribe, () => selector(state));
}

/**
 * Live data of `symbol`. Nothing while another symbol is on screen, so a component never sees the data of a symbol it
 * does not name. The same selector rule as for useRealtime.
 */
export function useMarket<T>(symbol: Ticker, selector: (m: Market) => T): T {
  return useRealtime((s) => selector(s.symbol === symbol ? s.market : NO_DATA));
}

/** Called synchronously for every live trade of `symbol` (for imperative consumers such as the chart). */
export function subscribeTrades(symbol: Ticker, onTrade: (t: Trade) => void): () => void {
  const entry = { symbol, onTrade };
  tradeListeners.add(entry);
  return () => tradeListeners.delete(entry);
}

// --- symbol on screen ---

let reopenStream: (() => void) | null = null;

/** Puts another symbol on screen. The data of the previous one is dropped at once; coming back starts anew. */
export function viewSymbol(symbol: Ticker): void {
  if (symbol === state.symbol) return;
  rememberSymbol(symbol);
  pendingTrades = [];
  pendingOrderbook = null;
  pendingMarket = null;
  setState({ ...state, symbol, market: NO_DATA });
  reopenStream?.();
}

// --- seeding from REST snapshots (live data wins, answers for a symbol that has left the screen are dropped) ---

/** `initial` is newest → oldest (as returned by /api/market/trades). */
export function seedTrades(symbol: Ticker, initial: readonly Trade[]): void {
  if (symbol !== state.symbol || initial.length === 0) return;
  const live = state.market.trades;
  const oldestLive = live.length > 0 ? live[live.length - 1].time : Infinity;
  const older = initial.filter((t) => t.time < oldestLive);
  if (older.length === 0 || live.length >= MAX_TRADES) return;
  const trades = live.concat(older).slice(0, MAX_TRADES);
  patchMarket(
    live.length === 0 && state.market.lastPrice === null ? { trades, lastPrice: trades[0].price, lastPriceAt: trades[0].time } : { trades },
  );
}

export function seedOrderbook(symbol: Ticker, ob: Orderbook): void {
  if (symbol === state.symbol && state.market.orderbook === null && pendingOrderbook === null) patchMarket({ orderbook: ob });
}

export function seedPrice(symbol: Ticker, price: number, time: number | null): void {
  if (symbol === state.symbol && state.market.lastPrice === null) patchMarket({ lastPrice: price, lastPriceAt: time });
}

// --- EventSource ---

function parse(ev: MessageEvent): unknown {
  try {
    return JSON.parse(String(ev.data));
  } catch {
    return null;
  }
}

function isObject(v: unknown): v is object {
  return typeof v === 'object' && v !== null;
}

/** Whether an event is about the symbol on screen. Servers from before QQQ and SQQQ name none and mean TQQQ. */
function onScreen(d: object): boolean {
  return ('symbol' in d ? d.symbol : DEFAULT_SYMBOL) === state.symbol;
}

let started = false;

/** Opens the app-wide SSE connection once. Safe to call repeatedly. */
export function startRealtime(qc: QueryClient): void {
  if (started) return;
  started = true;

  let es: EventSource | null = null;
  // After a symbol change: the connection for the previous symbol. It goes on delivering order, fill and kill-switch
  // events until the new one is open, so none is missed in between.
  let outgoing: EventSource | null = null;
  let everOpened = false;
  let retryMs = 2000;
  let retryTimer = 0;

  /** Events missed while disconnected are not replayed; refetch what they would have changed. */
  const refetchMissed = () => {
    invalidateTradingState(qc);
    void qc.invalidateQueries({ queryKey: queryKeys.killSwitch });
    void qc.invalidateQueries({ queryKey: queryKeys.me });
  };

  const connect = () => {
    const source = new EventSource(apiUrl(`/api/stream?symbols=${state.symbol}`));
    es = source;

    source.addEventListener('open', () => {
      if (es !== source) {
        refetchMissed(); // the outgoing connection was lost and came back
        return;
      }
      const seamless = outgoing?.readyState === EventSource.OPEN;
      outgoing?.close();
      outgoing = null;
      retryMs = 2000;
      patch({ sse: 'open' });
      if (everOpened && !seamless) refetchMissed();
      everOpened = true;
    });

    source.addEventListener('error', () => {
      if (es !== source) return;
      if (source.readyState === EventSource.CLOSED) {
        // Non-retriable failure (HTTP error, e.g. expired Access session): reconnect ourselves with backoff and let
        // a REST call surface the reason (a 401 raises the session banner). At the limit of streams per user, the
        // outgoing one holds the very place this one needs; what it would have delivered is refetched on `open`.
        outgoing?.close();
        outgoing = null;
        es = null;
        patch({ sse: 'reconnecting' });
        void qc.invalidateQueries({ queryKey: queryKeys.me });
        retryTimer = window.setTimeout(connect, retryMs);
        retryMs = Math.min(retryMs * 2, 60_000);
      } else {
        patch({ sse: 'reconnecting' });
      }
    });

    source.addEventListener('status', (ev) => {
      const d = parse(ev);
      if (isObject(d) && 'state' in d) patch({ toss: d as StreamStatus });
    });

    source.addEventListener('trade', (ev) => {
      const d = parse(ev);
      if (!isObject(d) || !('price' in d) || !onScreen(d)) return;
      const t = d as Trade;
      pendingTrades.push(t);
      if (pendingTrades.length > MAX_TRADES) pendingTrades.shift();
      schedule();
      for (const l of tradeListeners) if (l.symbol === state.symbol) l.onTrade(t);
    });

    source.addEventListener('orderbook', (ev) => {
      const d = parse(ev);
      if (!isObject(d) || !('asks' in d) || !onScreen(d)) return;
      pendingOrderbook = d as Orderbook;
      schedule();
    });

    const onTradingEvent = () => invalidateTradingState(qc);
    source.addEventListener('order', onTradingEvent);
    source.addEventListener('fill', onTradingEvent);

    source.addEventListener('killswitch', (ev) => {
      const d = parse(ev);
      if (isObject(d) && 'active' in d) applyKillSwitch(qc, d as KillSwitch);
      void qc.invalidateQueries({ queryKey: queryKeys.killSwitch });
    });
  };

  connect();

  reopenStream = () => {
    window.clearTimeout(retryTimer);
    // While an earlier change is still under way, its half-open connection is replaced and the outgoing one stays.
    if (outgoing) es?.close();
    else outgoing = es;
    connect();
  };

  // Closing on pagehide keeps the page eligible for the back/forward cache. A restored page keeps its JS state,
  // so mark the stream as down right away and reconnect on pageshow; the `open` handler then refetches whatever
  // the missed events would have changed.
  window.addEventListener('pagehide', () => {
    window.clearTimeout(retryTimer);
    es?.close();
    outgoing?.close();
    es = null;
    outgoing = null;
    patch({ sse: 'reconnecting' });
  });
  window.addEventListener('pageshow', (ev) => {
    if (!ev.persisted || es) return;
    window.clearTimeout(retryTimer);
    retryMs = 2000;
    everOpened = true;
    patch({ sse: 'reconnecting' });
    connect();
  });
}
