import type { ChartInterval } from '../lib/candles';
import { DEFAULT_SYMBOL, type Scope, type Ticker } from '../lib/symbols';
import { ApiError, request } from './client';
import type {
  BuyingPowerResponse,
  CandlesResponse,
  Credentials,
  CredentialsInput,
  CredentialsTestResult,
  DrawingsResponse,
  FillsResponse,
  HoldingsResponse,
  KillSwitch,
  KillSwitchRequest,
  KillSwitchResult,
  Me,
  Orderbook,
  OrdersResponse,
  OrderStatusFilter,
  PlaceOrderRequest,
  PlaceOrderResponse,
  PriceResponse,
  SaveDrawingsResponse,
  Settings,
  SettingsUpdate,
  Stats,
  SyncResponse,
  TradesResponse,
} from './types';

const enc = encodeURIComponent;

/** GET of a symbol's data. A server that does not know the symbol answers with TQQQ data, which must not pass for it. */
async function ofSymbol<T extends { symbol?: string }>(symbol: Scope, path: string): Promise<T> {
  const res = await request<T>('GET', `${path}${path.includes('?') ? '&' : '?'}symbol=${symbol}`);
  if ((res.symbol ?? DEFAULT_SYMBOL) !== symbol) {
    throw new ApiError(400, 'symbol-mismatch', '서버가 아직 TQQQ만 지원합니다. 서버 배포를 확인해 주세요.');
  }
  return res;
}

export const api = {
  me: () => request<Me>('GET', '/api/me'),

  settings: () => request<Settings>('GET', '/api/settings'),
  saveSettings: (body: SettingsUpdate) => request<Settings>('POST', '/api/settings', body),

  credentials: () => request<Credentials>('GET', '/api/credentials'),
  saveCredentials: (body: CredentialsInput) => request<Credentials>('POST', '/api/credentials', body),
  deleteCredentials: () => request<Credentials>('DELETE', '/api/credentials'),
  testCredentials: () => request<CredentialsTestResult>('POST', '/api/credentials/test'),

  testTelegram: () => request<{ ok: true }>('POST', '/api/telegram/test'),

  /** The newest `count` bars, or those right before `before` (epoch seconds, exclusive). */
  candles: (symbol: Ticker, interval: ChartInterval, count: number, before?: number) =>
    ofSymbol<CandlesResponse>(
      symbol,
      `/api/market/candles?interval=${interval}&count=${count}${before === undefined ? '' : `&before=${before}`}`,
    ),
  orderbook: (symbol: Ticker) => ofSymbol<Orderbook>(symbol, '/api/market/orderbook'),
  trades: (symbol: Ticker, count: number) => ofSymbol<TradesResponse>(symbol, `/api/market/trades?count=${count}`),
  price: (symbol: Ticker) => ofSymbol<PriceResponse>(symbol, '/api/market/price'),

  /** All symbols held. */
  holdings: () => ofSymbol<HoldingsResponse>('ALL', '/api/account/holdings'),
  buyingPower: () => request<BuyingPowerResponse>('GET', '/api/account/buying-power'),

  /** All symbols together; every order names its own. */
  orders: (status: OrderStatusFilter) => ofSymbol<OrdersResponse>('ALL', `/api/orders?status=${status}`),
  placeOrder: (body: PlaceOrderRequest) => request<PlaceOrderResponse>('POST', '/api/orders', body),
  modifyOrder: (orderId: string, price: number | string) =>
    request<{ orderId: string }>('POST', `/api/orders/${enc(orderId)}/modify`, { price }),
  cancelOrder: (orderId: string) => request<{ orderId: string }>('POST', `/api/orders/${enc(orderId)}/cancel`),

  killSwitch: () => request<KillSwitch>('GET', '/api/killswitch'),
  setKillSwitch: (body: KillSwitchRequest) => request<KillSwitchResult>('POST', '/api/killswitch', body),

  drawings: (symbol: Ticker) => ofSymbol<DrawingsResponse>(symbol, '/api/drawings'),
  saveDrawings: (symbol: Ticker, data: unknown) => request<SaveDrawingsResponse>('POST', '/api/drawings', { symbol, data }),

  sync: () => request<SyncResponse>('POST', '/api/sync'),
  /** All symbols together; every fill names its own. */
  fills: () => request<FillsResponse>('GET', '/api/fills?symbol=ALL'),
  stats: (scope: Scope) => ofSymbol<Stats>(scope, '/api/stats'),
};
