// Library-agnostic chart contract. Code outside src/chart/ uses only these types (DESIGN.md §5).

import type { Candle } from '../api/types';
import type { ChartInterval } from '../lib/candles';

export type BarPage = {
  /** Ascending by `time` (epoch seconds, bar start). */
  bars: Candle[];
  /** There are bars before the first one. */
  more: boolean;
};

/** Supplies the bars of one symbol to the chart. */
export interface CandleFeed {
  /** The newest bars. */
  load(interval: ChartInterval): Promise<BarPage>;
  /**
   * The bars right before `before` (epoch seconds, start of the oldest bar on the chart). Null when past prices were
   * adjusted since that bar was loaded: the old and the new bars do not fit together, so all have to be loaded again.
   */
  loadOlder(interval: ChartInterval, before: number): Promise<BarPage | null>;
  /** Live updates of the current bar (same `time` overwrites, larger `time` appends). Returns unsubscribe. */
  subscribe(interval: ChartInterval, onBar: (bar: Candle) => void): () => void;
}

/** What the chart is loading, or why it could not. A failure leaves the bars on the chart in place. */
export type LoadState = {
  status: 'loading' | 'ready' | 'error';
  /** It is about the bars before those on the chart, not about the newest ones. */
  older: boolean;
  error: unknown;
  /** The oldest bar there is is on the chart. */
  complete: boolean;
  /** There are no bars on the chart, so there is nothing to draw on. */
  blank: boolean;
};

/** One of my fills, drawn as a buy/sell marker (not a drawing; never saved). */
export type ChartMarker = { time: number /* epoch ms */; side: 'BUY' | 'SELL'; price: number; quantity: number };

/** `minPoints`: with fewer nothing is drawn. A drawing ended early by a double click may have fewer than its tool asks for. */
export const DRAWING_TOOLS = [
  { name: 'segment', label: '선분', minPoints: 2 },
  { name: 'rayLine', label: '반직선', minPoints: 2 },
  { name: 'straightLine', label: '직선', minPoints: 2 },
  { name: 'horizontalStraightLine', label: '수평선', minPoints: 1 },
  { name: 'horizontalRayLine', label: '수평 반직선', minPoints: 1 },
  { name: 'priceLine', label: '가격선', minPoints: 1 },
  { name: 'verticalStraightLine', label: '수직선', minPoints: 1 },
  { name: 'parallelStraightLine', label: '평행 채널', minPoints: 2 },
  { name: 'fibonacciLine', label: '피보나치', minPoints: 2 },
  { name: 'rect', label: '사각형', minPoints: 2 },
  { name: 'brush', label: '브러시', minPoints: 2 },
  { name: 'simpleAnnotation', label: '주석', minPoints: 1 },
] as const;

export type DrawingTool = (typeof DRAWING_TOOLS)[number]['name'];

/** Built-in indicators the user can toggle, in pane order. `subPane` ones get their own pane below the candles. */
export const INDICATORS = [
  { name: 'MA', label: 'MA', title: '이동평균', subPane: false },
  { name: 'EMA', label: 'EMA', title: '지수이동평균', subPane: false },
  { name: 'BOLL', label: '볼린저', title: '볼린저 밴드', subPane: false },
  { name: 'VOL', label: '거래량', title: '거래량', subPane: true },
  { name: 'RSI', label: 'RSI', title: '상대강도지수', subPane: true },
  { name: 'MACD', label: 'MACD', title: '이동평균 수렴·확산', subPane: true },
] as const;

export type IndicatorName = (typeof INDICATORS)[number]['name'];

const DEFAULT_INDICATORS: readonly IndicatorName[] = ['MA', 'VOL'];
export const SUB_PANE_HEIGHT = 80;

/** Stored indicator names → known ones in INDICATORS order; the default set when nothing valid is stored. */
export function parseIndicators(stored: unknown): readonly IndicatorName[] {
  if (!Array.isArray(stored)) return DEFAULT_INDICATORS;
  return INDICATORS.filter((i) => stored.includes(i.name)).map((i) => i.name);
}

/** Persisted drawing (DESIGN.md §5 `/api/drawings` data, version 2). Coordinates are timestamp based. */
export type SavedOverlay = {
  name: string;
  id: string;
  groupId: string;
  paneId: string;
  points: { timestamp: number; value: number }[];
  lock: boolean;
  visible: boolean;
  zLevel: number;
  mode: string;
  styles: unknown;
  extendData: unknown;
};
export type DrawingsDoc = { version: 2; overlays: SavedOverlay[] };

/**
 * Whether enough points are left to see the drawing. One without any is worse than useless: the library takes it for a
 * drawing that was just begun, and the next clicks on the chart for its points.
 */
export function isDrawable({ name, points }: SavedOverlay): boolean {
  return points.length >= (DRAWING_TOOLS.find((t) => t.name === name)?.minPoints ?? 1);
}

export interface ChartAdapter {
  /** Switches the bar interval; reloads bars through the feed. Drawings and, within a few pages, the place viewed are kept. */
  setInterval(interval: ChartInterval): void;
  /** Calls `cb` at once and after every change. */
  onLoadChange(cb: (state: LoadState) => void): () => void;
  /** Repeats the request that failed last. */
  retryLoad(): void;
  /** Shows exactly these indicators. Drawings on a hidden indicator pane are kept and come back with it. */
  setIndicators(names: readonly IndicatorName[]): void;
  /** Replaces my buy/sell fill markers. */
  setMarkers(markers: readonly ChartMarker[]): void;
  /** Starts drawing with `tool` (the next clicks on the chart place its points). */
  startDrawing(tool: DrawingTool, text?: string): void;
  /** Removes the selected drawing; false when nothing visible is selected. */
  removeSelectedDrawing(): boolean;
  clearDrawings(): void;
  /** Replaces all drawings with a stored document (does not fire onDrawingsChange). */
  loadDrawings(doc: DrawingsDoc): void;
  saveDrawings(): DrawingsDoc;
  /** Fires after a drawing is created, moved/edited or removed by the user. */
  onDrawingsChange(cb: (doc: DrawingsDoc) => void): () => void;
  onSelectionChange(cb: (selected: boolean) => void): () => void;
  resize(): void;
  scrollToLatest(): void;
  destroy(): void;
}

/** Validates one stored overlay and fills defaults for optional fields; null when unusable. */
function normalizeOverlay(v: unknown): SavedOverlay | null {
  if (typeof v !== 'object' || v === null) return null;
  if (!('name' in v) || typeof v.name !== 'string' || !('id' in v) || typeof v.id !== 'string') return null;
  if (!('points' in v) || !Array.isArray(v.points)) return null;
  const points: SavedOverlay['points'] = [];
  for (const p of v.points as unknown[]) {
    if (typeof p !== 'object' || p === null || !('timestamp' in p) || !('value' in p)) return null;
    if (typeof p.timestamp !== 'number' || typeof p.value !== 'number') return null;
    points.push({ timestamp: p.timestamp, value: p.value });
  }
  return {
    name: v.name,
    id: v.id,
    groupId: 'groupId' in v && typeof v.groupId === 'string' ? v.groupId : '',
    paneId: 'paneId' in v && typeof v.paneId === 'string' ? v.paneId : '',
    points,
    lock: 'lock' in v && v.lock === true,
    visible: !('visible' in v) || v.visible !== false,
    zLevel: 'zLevel' in v && typeof v.zLevel === 'number' ? v.zLevel : 0,
    mode: 'mode' in v && typeof v.mode === 'string' ? v.mode : 'normal',
    styles: 'styles' in v ? v.styles : null,
    extendData: 'extendData' in v ? v.extendData : null,
  };
}

/** Tolerant parse of stored drawings JSON; unknown versions and entries that are malformed or lost their points are dropped. */
export function parseDrawingsDoc(data: unknown): DrawingsDoc {
  if (typeof data !== 'object' || data === null || !('version' in data) || data.version !== 2 || !('overlays' in data)) {
    return { version: 2, overlays: [] };
  }
  const raw = data.overlays;
  const overlays: SavedOverlay[] = [];
  if (Array.isArray(raw)) {
    for (const item of raw as unknown[]) {
      const o = normalizeOverlay(item);
      if (o && isDrawable(o)) overlays.push(o);
    }
  }
  return { version: 2, overlays };
}
