import { createContext, useContext, useMemo, useState } from 'react';
import {
  queryOptions,
  useMutation,
  useMutationState,
  useQuery,
  useQueryClient,
  type QueryClient,
  type UseMutationResult,
} from '@tanstack/react-query';
import { INTERVALS, type ChartInterval } from '../lib/candles';
import { orderAccepted, orderFailed, orderSent } from '../lib/sentOrders';
import type { Scope, Ticker } from '../lib/symbols';
import { drawingsNotSaved, drawingsSaved, unsavedDrawingsOf } from '../lib/unsavedDrawings';
import { api } from './endpoints';
import type {
  DrawingsResponse,
  KillSwitch,
  KillSwitchRequest,
  OrderStatusFilter,
  PlaceOrderRequest,
  PlaceOrderResponse,
  Settings,
  SettingsUpdate,
} from './types';

export const queryKeys = {
  me: ['me'] as const,
  settings: ['settings'] as const,
  credentials: ['credentials'] as const,
  candles: (symbol: Ticker, interval: ChartInterval, before?: number) => ['candles', symbol, interval, before ?? 'latest'] as const,
  orderbook: (symbol: Ticker) => ['orderbook', symbol] as const,
  trades: (symbol: Ticker) => ['trades', symbol] as const,
  price: (symbol: Ticker) => ['price', symbol] as const,
  holdings: ['holdings'] as const,
  buyingPower: ['buying-power'] as const,
  ordersAll: ['orders'] as const,
  orders: (status: OrderStatusFilter) => ['orders', status] as const,
  killSwitch: ['killswitch'] as const,
  drawings: (symbol: Ticker) => ['drawings', symbol] as const,
  fills: ['fills'] as const,
  statsAll: ['stats'] as const,
  stats: (scope: Scope) => ['stats', scope] as const,
};

/** Keys that change when an order or fill happens (DESIGN.md §5). */
export function invalidateTradingState(qc: QueryClient): void {
  for (const key of [queryKeys.ordersAll, queryKeys.fills, queryKeys.holdings, queryKeys.buyingPower, queryKeys.statsAll]) {
    void qc.invalidateQueries({ queryKey: key });
  }
}

export function applyKillSwitch(qc: QueryClient, ks: KillSwitch): void {
  qc.setQueryData<KillSwitch>(queryKeys.killSwitch, { active: ks.active, activatedAt: ks.activatedAt });
  void qc.invalidateQueries({ queryKey: queryKeys.me });
}

// --- queries ---

export const useMe = () => useQuery({ queryKey: queryKeys.me, queryFn: api.me, staleTime: 30_000 });
export const useSettings = () => useQuery({ queryKey: queryKeys.settings, queryFn: api.settings });
export const useCredentials = () => useQuery({ queryKey: queryKeys.credentials, queryFn: api.credentials });

/**
 * One page of bars, fetched imperatively by the chart feed. Never answered from the Query cache: the newest bars go on
 * changing, and the server keeps the old ones.
 */
export function candlesQuery(symbol: Ticker, interval: ChartInterval, before?: number) {
  return queryOptions({
    queryKey: queryKeys.candles(symbol, interval, before),
    queryFn: () => api.candles(symbol, interval, INTERVALS[interval].page, before),
    staleTime: 0,
    gcTime: 0,
  });
}

// Snapshots that fill the realtime store until live data arrives. gcTime 0: a symbol that is viewed again after a while
// must start from a new snapshot, not from the one of its first visit.
const snapshot = { staleTime: Infinity, gcTime: 0 } as const;
export const useOrderbook = (symbol: Ticker) =>
  useQuery({ queryKey: queryKeys.orderbook(symbol), queryFn: () => api.orderbook(symbol), ...snapshot });
export const useRecentTrades = (symbol: Ticker) =>
  useQuery({ queryKey: queryKeys.trades(symbol), queryFn: () => api.trades(symbol, 50), ...snapshot });
export const usePrice = (symbol: Ticker) =>
  useQuery({ queryKey: queryKeys.price(symbol), queryFn: () => api.price(symbol), ...snapshot });

export const useHoldings = (refetchInterval: number | false = false) =>
  useQuery({ queryKey: queryKeys.holdings, queryFn: api.holdings, refetchInterval });
export const useBuyingPower = () => useQuery({ queryKey: queryKeys.buyingPower, queryFn: api.buyingPower });
export const useOrders = (status: OrderStatusFilter) =>
  useQuery({ queryKey: queryKeys.orders(status), queryFn: () => api.orders(status) });
export const useKillSwitch = () => useQuery({ queryKey: queryKeys.killSwitch, queryFn: api.killSwitch });
export const useDrawings = (symbol: Ticker) =>
  useQuery({
    queryKey: queryKeys.drawings(symbol),
    queryFn: (): DrawingsResponse | Promise<DrawingsResponse> => {
      const unsaved = unsavedDrawingsOf(symbol);
      return unsaved ? { symbol, data: unsaved.data, updatedAt: null } : api.drawings(symbol);
    },
    staleTime: Infinity,
    refetchOnWindowFocus: false,
  });
export const useFills = () => useQuery({ queryKey: queryKeys.fills, queryFn: api.fills });
export const useStats = (scope: Scope) => useQuery({ queryKey: queryKeys.stats(scope), queryFn: () => api.stats(scope) });

// --- mutations ---

export function useSaveSettings() {
  const qc = useQueryClient();
  return useMutation({
    mutationFn: (body: SettingsUpdate) => api.saveSettings(body),
    onSuccess: (settings) => {
      qc.setQueryData(queryKeys.settings, settings);
      void qc.invalidateQueries({ queryKey: queryKeys.me });
    },
  });
}

const saveUiKey = ['settings', 'ui'] as const;

/**
 * One change to the `ui` object: returns the keys to write, derived from the object it is given. It runs on the latest
 * stored object and on the one on screen, possibly after it was already applied, so repeating it must change nothing.
 */
export type UiUpdate = (ui: Settings['ui']) => Settings['ui'];

const applyUiUpdate = (ui: Settings['ui'], update: UiUpdate): Settings['ui'] => ({ ...ui, ...update(ui) });

/**
 * Applies a change to the stored `ui` object. The server replaces `ui` as a whole, so the latest object (other windows
 * may have changed it) is read right before writing, and the writes of this tab run one at a time.
 */
export function useSaveUi() {
  const qc = useQueryClient();
  // The mutation's own `error` follows the latest call only, but an earlier save may fail while later ones wait.
  const [error, setError] = useState<unknown>(null);
  const { mutate, isPending } = useMutation({
    mutationKey: saveUiKey,
    scope: { id: 'settings-ui' },
    mutationFn: async (update: UiUpdate) => {
      const { ui } = await api.settings();
      return api.saveSettings({ ui: applyUiUpdate(ui, update) });
    },
    onSuccess: (settings) => {
      qc.setQueryData(queryKeys.settings, settings);
      void qc.invalidateQueries({ queryKey: queryKeys.me });
    },
    onError: (err) => setError(err),
  });
  return {
    /** Last failure; stays until a change is made after all saves are done. */
    error,
    save: (update: UiUpdate) => {
      if (!isPending) setError(null);
      mutate(update);
    },
  };
}

/** The `ui` object with the changes still being saved applied; undefined until settings are loaded. */
export function useUi(): Settings['ui'] | undefined {
  const stored = useSettings().data?.ui;
  const pending = useMutationState({
    filters: { mutationKey: saveUiKey, status: 'pending' },
    select: (m) => m.state.variables as UiUpdate,
  });
  return useMemo(() => stored && pending.reduce(applyUiUpdate, stored), [stored, pending]);
}

export function useDeleteCredentials() {
  const qc = useQueryClient();
  return useMutation({
    mutationFn: api.deleteCredentials,
    onSuccess: (creds) => {
      qc.setQueryData(queryKeys.credentials, creds);
      void qc.invalidateQueries({ queryKey: queryKeys.me });
    },
  });
}

export function useTestCredentials() {
  const qc = useQueryClient();
  return useMutation({
    mutationFn: api.testCredentials,
    onSettled: () => {
      void qc.invalidateQueries({ queryKey: queryKeys.credentials });
      void qc.invalidateQueries({ queryKey: queryKeys.me });
    },
  });
}

export const useTestTelegram = () => useMutation({ mutationFn: api.testTelegram });

export type PlaceOrderMutation = UseMutationResult<PlaceOrderResponse, Error, PlaceOrderRequest, number>;

/**
 * The one mutation all orders go through. It belongs to the layout, which outlives the pages: whoever leaves the trade
 * page while an answer is awaited still finds the order under way, or its result, when coming back.
 */
export const PlaceOrderContext = createContext<PlaceOrderMutation | null>(null);

export function useSharedPlaceOrder(): PlaceOrderMutation {
  const placeOrder = useContext(PlaceOrderContext);
  if (!placeOrder) throw new Error('PlaceOrderContext is missing');
  return placeOrder;
}

export function usePlaceOrder(): PlaceOrderMutation {
  const qc = useQueryClient();
  return useMutation({
    mutationFn: (body: PlaceOrderRequest) => api.placeOrder(body),
    onMutate: orderSent,
    onSuccess: (_res, order, sentAt) => orderAccepted(order, sentAt),
    onError: (error, order, sentAt) => orderFailed(order, sentAt ?? Date.now(), error),
    onSettled: () => {
      void qc.invalidateQueries({ queryKey: queryKeys.ordersAll });
      void qc.invalidateQueries({ queryKey: queryKeys.buyingPower });
    },
  });
}

export function useModifyOrder() {
  const qc = useQueryClient();
  return useMutation({
    mutationFn: (v: { orderId: string; price: string }) => api.modifyOrder(v.orderId, v.price),
    onSettled: () => {
      void qc.invalidateQueries({ queryKey: queryKeys.ordersAll });
      void qc.invalidateQueries({ queryKey: queryKeys.buyingPower });
    },
  });
}

export function useCancelOrder() {
  const qc = useQueryClient();
  return useMutation({
    mutationFn: (orderId: string) => api.cancelOrder(orderId),
    onSettled: () => {
      void qc.invalidateQueries({ queryKey: queryKeys.ordersAll });
      void qc.invalidateQueries({ queryKey: queryKeys.buyingPower });
    },
  });
}

export function useSetKillSwitch() {
  const qc = useQueryClient();
  return useMutation({
    mutationFn: (body: KillSwitchRequest) => api.setKillSwitch(body),
    onSuccess: (result) => applyKillSwitch(qc, result),
    onSettled: () => {
      void qc.invalidateQueries({ queryKey: queryKeys.killSwitch });
      void qc.invalidateQueries({ queryKey: queryKeys.ordersAll });
      void qc.invalidateQueries({ queryKey: queryKeys.buyingPower });
    },
  });
}

export function useSaveDrawings(symbol: Ticker) {
  const qc = useQueryClient();
  return useMutation({
    mutationFn: (data: unknown) => api.saveDrawings(symbol, data),
    scope: { id: `drawings-${symbol}` },
    retry: 2, // saving the same document twice changes nothing
    // Before the server answers: the chart may be left and opened again in the meantime.
    onMutate: (data) => {
      qc.setQueryData<DrawingsResponse>(queryKeys.drawings(symbol), { symbol, data, updatedAt: null });
    },
    onSuccess: () => drawingsSaved(symbol),
    onError: (error, data) => drawingsNotSaved({ symbol, data, error }),
  });
}

export function useSync() {
  const qc = useQueryClient();
  return useMutation({
    mutationFn: api.sync,
    onSuccess: () => {
      invalidateTradingState(qc);
      void qc.invalidateQueries({ queryKey: queryKeys.me });
    },
  });
}
