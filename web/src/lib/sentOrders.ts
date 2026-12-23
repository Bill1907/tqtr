// Orders that were sent and whose result is not known (DESIGN.md §9). Toss may have accepted them, so sending the same
// order again has to repeat the same clientOrderId: under a new one it would be a second order. That is why they are
// kept here, apart from the order panel, which is made anew with every symbol, and in sessionStorage across reloads.

import { useEffect, useReducer, useSyncExternalStore } from 'react';
import { ApiError, errorMessage } from '../api/client';
import type { PlaceOrderRequest } from '../api/types';
import { SYMBOLS } from './symbols';

/** An order, sent once or several times under one ID, that Toss may have accepted. */
export type SentOrder = {
  request: PlaceOrderRequest;
  /** Epoch ms of the first time. Never moves: from here on Toss may have an order, and counts the life of its ID. */
  sentAt: number;
  /** Why the result of a request is unknown. Null while that is true of none. */
  problem: string | null;
  /** Requests whose answer is still to come. */
  awaited: number;
};

/**
 * Toss recognizes a clientOrderId for 10 minutes; after that the same one makes a new order. The minute less covers the
 * way to Toss and the time a confirmation stays open.
 */
const REPEATABLE_MS = 9 * 60_000;
const STORAGE_KEY = 'tqtr.sentOrders';
const RELOADED = '응답을 받기 전에 페이지가 닫히거나 새로고침되었습니다.';

/** Failures with a 5xx status that still say for certain that Toss did not take the order: it refused who was asking. */
const REFUSED_ACCESS: Record<string, true | undefined> = {
  'ip-not-allowed': true,
  invalid_client: true,
  'invalid-token': true,
  'expired-token': true,
  'token-revoked': true,
  'login-user-not-found': true,
  forbidden: true,
  'account-not-found': true,
  'upstream-auth-failed': true,
  'proxy-misconfigured': true,
};

/** Whether an order may have been accepted although placing it failed with `error`. When in doubt, it may. */
export function mayHaveBeenAccepted(error: unknown): boolean {
  if (!(error instanceof ApiError)) return true;
  if (error.status === 408 || error.code === 'request-in-progress') return true;
  if (error.status >= 400 && error.status < 500) return false;
  return REFUSED_ACCESS[error.code] !== true;
}

function isSentOrder(v: unknown): v is SentOrder {
  if (typeof v !== 'object' || v === null || !('request' in v) || !('sentAt' in v) || typeof v.sentAt !== 'number') return false;
  const r = v.request;
  return (
    typeof r === 'object' &&
    r !== null &&
    'clientOrderId' in r &&
    typeof r.clientOrderId === 'string' &&
    'symbol' in r &&
    SYMBOLS.some((s) => s === r.symbol) &&
    'side' in r &&
    (r.side === 'BUY' || r.side === 'SELL') &&
    'orderType' in r &&
    (r.orderType === 'LIMIT' || r.orderType === 'MARKET') &&
    'quantity' in r
  );
}

function restore(): readonly SentOrder[] {
  try {
    const stored: unknown = JSON.parse(window.sessionStorage.getItem(STORAGE_KEY) ?? '[]');
    if (!Array.isArray(stored)) return [];
    return stored.filter(isSentOrder).map((o) => ({ ...o, problem: o.problem ?? RELOADED, awaited: 0 }));
  } catch {
    return []; // storage is blocked or damaged
  }
}

let orders = restore();
const listeners = new Set<() => void>();

function update(next: readonly SentOrder[]): void {
  orders = next;
  try {
    window.sessionStorage.setItem(STORAGE_KEY, JSON.stringify(next));
  } catch {
    // Storage is blocked: they are remembered until the page is reloaded.
  }
  for (const l of listeners) l();
}

const byId = (request: PlaceOrderRequest) => orders.find((o) => o.request.clientOrderId === request.clientOrderId);

/** Replaces or adds the record of an ID. One that neither awaits an answer nor lost one has nothing left to tell. */
function record(clientOrderId: string, order: SentOrder | null): void {
  const others = orders.filter((o) => o.request.clientOrderId !== clientOrderId);
  update(order && (order.problem !== null || order.awaited > 0) ? [...others, order] : others);
}

type OrderContent = Omit<PlaceOrderRequest, 'clientOrderId'>;

/** `50` and `50.00` are the same price: typed again, it is still the same order. */
function sameContent(a: OrderContent, b: OrderContent): boolean {
  return (
    a.symbol === b.symbol &&
    a.side === b.side &&
    a.orderType === b.orderType &&
    Number(a.quantity) === Number(b.quantity) &&
    (a.orderType === 'MARKET' || Number(a.price) === Number(b.price))
  );
}

/** The order of the same content whose result is not known, if there is one. */
export const findSent = (order: OrderContent): SentOrder | undefined => orders.find((o) => sameContent(o.request, order));

/** Whether sending it again cannot make a second order. */
export const isRepeatable = (o: SentOrder, at = Date.now()): boolean => at - o.sentAt < REPEATABLE_MS;

/** The request to send for `order`: exactly the earlier one when its result is not known, else one with a new ID. */
export const requestFor = (order: OrderContent): PlaceOrderRequest =>
  findSent(order)?.request ?? { ...order, clientOrderId: crypto.randomUUID() };

/** Call before a request leaves. Returns the time, which goes to the function that takes its answer. */
export function orderSent(request: PlaceOrderRequest): number {
  const now = Date.now();
  const earlier = byId(request) ?? { request, sentAt: now, problem: null, awaited: 0 };
  record(request.clientOrderId, { ...earlier, awaited: earlier.awaited + 1 });
  return now;
}

/** `sentAt`: from orderSent(). */
export function orderAccepted(request: PlaceOrderRequest, sentAt: number): void {
  const order = byId(request);
  // Sent when Toss may have forgotten the ID, it is an order besides the earlier one, which is as unknown as before.
  // The ID now stands for the accepted one, so the next of this content needs another.
  const besides = order && order.problem !== null && !isRepeatable(order, sentAt);
  record(
    request.clientOrderId,
    besides ? { ...order, request: { ...request, clientOrderId: crypto.randomUUID() }, awaited: 0 } : null,
  );
}

/** `sentAt`: from orderSent(). */
export function orderFailed(request: PlaceOrderRequest, sentAt: number, error: unknown): void {
  const order = byId(request) ?? { request, sentAt, problem: null, awaited: 1 };
  // A refusal is about this one request. It says nothing about the others under the same ID.
  const problem = mayHaveBeenAccepted(error) ? errorMessage(error) : order.problem;
  record(request.clientOrderId, { ...order, problem, awaited: order.awaited - 1 });
}

/** The user has looked up what became of it. That does not cover a request whose answer is still to come. */
export function orderLookedUp(order: SentOrder): void {
  record(order.request.clientOrderId, { ...order, problem: null });
}

function subscribe(listener: () => void): () => void {
  listeners.add(listener);
  return () => listeners.delete(listener);
}

const REPEATABLE_CHECK_MS = 10_000;

/** The orders whose result is not known, oldest first. Renders again in time for isRepeatable(). */
export function useUnknownOrders(): readonly SentOrder[] {
  const unknown = useSyncExternalStore(subscribe, () => orders).filter((o) => o.problem !== null);
  const [, renderAgain] = useReducer((n: number) => n + 1, 0);
  const any = unknown.length > 0;
  useEffect(() => {
    if (!any) return;
    const timer = window.setInterval(renderAgain, REPEATABLE_CHECK_MS);
    return () => window.clearInterval(timer);
  }, [any]);
  return unknown;
}
