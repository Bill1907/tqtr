// Server API types — exactly DESIGN.md §11. Prices/quantities/amounts are numbers, times are epoch ms,
// except Candle.time which is epoch seconds (bar start).

import type { Ticker } from '../lib/symbols';

export type Settings = { confirmOrders: boolean; telegramChatId: string | null; ui: Record<string, unknown> };
export type KillSwitch = { active: boolean; activatedAt: number | null };
export type StreamStatus = { state: 'idle' | 'connecting' | 'open' | 'error'; message: string | null };
export type Credentials = {
  configured: boolean;
  clientIdMasked: string | null;
  secretMasked: string | null;
  updatedAt: number | null;
  accountSeq: number | null;
  token: { status: 'none' | 'valid' | 'expired'; expiresAt: number | null };
};
export type Candle = { time: number /* epoch 초, 봉 시작 */; open: number; high: number; low: number; close: number; volume: number };
export type Orderbook = {
  symbol?: string;
  time: number | null;
  asks: { price: number; volume: number }[];
  bids: { price: number; volume: number }[];
};
export type Trade = { symbol?: string; price: number; volume: number; time: number };
export type Holding = {
  quantity: number;
  averagePrice: number;
  lastPrice: number;
  marketValue: number;
  unrealizedPnl: number;
  unrealizedPnlRate: number;
  unrealizedPnlAfterCost: number;
};
export type Side = 'BUY' | 'SELL';
export type OrderType = 'LIMIT' | 'MARKET';
export type Order = {
  orderId: string;
  clientOrderId: string | null;
  symbol: string;
  side: Side;
  orderType: OrderType;
  status: string;
  price: number | null;
  quantity: number;
  filledQuantity: number;
  averageFilledPrice: number | null;
  orderedAt: number;
  canceledAt: number | null;
};
export type Fill = {
  orderId: string;
  symbol: string;
  side: Side;
  quantity: number;
  price: number;
  commission: number;
  tax: number;
  time: number;
};
export type TradeRecord = {
  time: number;
  orderId: string;
  symbol: string;
  quantity: number;
  price: number;
  averageCost: number;
  pnl: number;
};
export type StatsPeriod = '1w' | '1m' | '3m' | 'ytd' | 'all';
/** Trades closed since `from` (definitions: DESIGN.md §7). */
export type PeriodStats = {
  from: number | null; // 기간 시작(KST 00:00), 전체는 null
  tradeCount: number;
  wins: number;
  losses: number;
  winRate: number | null;
  totalRealized: number;
  avgWin: number | null;
  avgLoss: number | null;
  payoffRatio: number | null;
  maxWin: TradeRecord | null;
  maxLoss: TradeRecord | null;
  // 거래가 없으면 null. amount ≥ 0. 하락이 없으면 시각은 둘 다 null, 고점이 기간 시작(0)이면 peakTime만 null
  maxDrawdown: { amount: number; peakTime: number | null; troughTime: number | null } | null;
  avgHoldingMs: number | null;
};
export type Stats = {
  symbol?: string; // 종목 하나 또는 ALL
  asOf: number;
  lastSyncAt: number | null;
  currency: 'USD';
  basis: 'moving-average';
  periods: Record<StatsPeriod, PeriodStats>;
  daily: { date: string /* YYYY-MM-DD KST */; pnl: number; trades: number }[];
  monthly: { month: string /* YYYY-MM */; pnl: number; trades: number }[];
  equityCurve: { time: number; cumulative: number }[];
  trades: TradeRecord[]; // 최신 200건, 최신→오래된
  positions: { symbol: string; quantity: number; averagePrice: number; unmatchedSellQuantity: number }[]; // 기록된 체결 기준
};

// Request / response envelopes

export type Me = {
  email: string;
  settings: Settings;
  killSwitch: KillSwitch;
  credentialsConfigured: boolean;
  stream: StreamStatus;
};
export type SettingsUpdate = { confirmOrders?: boolean; telegramChatId?: string | null; ui?: Record<string, unknown> };
export type CredentialsInput = { clientId: string; clientSecret: string };
export type CredentialsTestResult = { ok: true; tokenExpiresAt: number; accountSeq: number };
export type CandlesResponse = {
  symbol?: string;
  candles: Candle[]; // 오래된→최신
  more: boolean; // 더 오래된 봉이 있음
  revision: number; // 다르면 그 사이 수정주가가 바뀌어 이미 받은 봉과 이어지지 않음
};
export type TradesResponse = { symbol?: string; trades: Trade[] };
export type PriceResponse = { symbol: string; lastPrice: number; time: number | null };
export type HoldingsResponse = { symbol?: string; positions: (Holding & { symbol: string })[] }; // 보유 중인 종목만
export type BuyingPowerResponse = { currency: 'USD'; cashBuyingPower: number };
export type OrderStatusFilter = 'OPEN' | 'CLOSED';
export type OrdersResponse = { symbol?: string; orders: Order[] };
export type PlaceOrderRequest = {
  symbol: Ticker;
  side: Side;
  orderType: OrderType;
  quantity: number | string;
  price?: number | string;
  clientOrderId: string;
};
export type PlaceOrderResponse = { orderId: string; clientOrderId: string };
export type KillSwitchRequest = { active: boolean; cancelOpenOrders?: boolean };
export type KillSwitchResult = KillSwitch & {
  canceled: string[];
  canceledOrders?: { orderId: string; symbol: string }[]; // QQQ·SQQQ를 모르는 서버에는 없음
  failed: { orderId: string; symbol?: string | null; code: string; message: string }[];
};
export type DrawingsResponse = { symbol: string; data: unknown | null; updatedAt: number | null };
export type SaveDrawingsResponse = { symbol: string; updatedAt: number };
export type SyncResponse = { orders: number; newFills: number; lastSyncAt: number };
export type FillsResponse = { fills: Fill[] };

// SSE /api/stream event payloads
export type OrderEvent = { event: string; order: Order };
export type HelloEvent = { email: string };
