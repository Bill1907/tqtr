// KLineChart v10 implementation of ChartAdapter. The ONLY module that imports klinecharts (DESIGN.md §5).

import {
  dispose,
  init,
  registerLocale,
  registerOverlay,
  type DataLoaderGetBarsParams,
  type DataLoaderSubscribeBarParams,
  type DeepPartial,
  type IndicatorCreate,
  type KLineData,
  type Overlay,
  type OverlayCreate,
  type OverlayEvent,
  type OverlayMode,
  type OverlayStyle,
  type Period,
  type SmoothLineStyle,
} from 'klinecharts';
import type { Candle } from '../api/types';
import type { ChartInterval } from '../lib/candles';
import type { Ticker } from '../lib/symbols';
import {
  INDICATORS,
  SUB_PANE_HEIGHT,
  isDrawable,
  type BarPage,
  type CandleFeed,
  type ChartAdapter,
  type ChartMarker,
  type DrawingsDoc,
  type DrawingTool,
  type IndicatorName,
  type LoadState,
  type SavedOverlay,
} from './types';

const DRAWINGS_GROUP = 'drawings';
/** System overlays (my fills); never saved. */
const FILLS_GROUP = 'system-fills';
const FILL_MARKER = 'tqtrFillMarker';
const CANDLE_PANE = 'candle_pane';
const LOCALE = 'ko-KR';
const UP = '#22c37a';
const DOWN = '#f0505a';
/** Overlay.currentStep: 1 until the first point is placed, counting up while drawing, -1 when finished. */
const OVERLAY_DRAW_START = 1;
const OVERLAY_DRAW_FINISHED = -1;
/** How many older pages a new interval may load at once to show the place that was viewed before. */
const CATCH_UP_PAGES = 4;
/**
 * How long the bars of the previous interval may stay under the title of the new one. A server that has the new bars at
 * hand answers sooner, and the chart changes at once instead of going blank in between.
 */
const PREVIOUS_BARS_MS = 150;
/** How often adjusted past prices may start the chart over before it gives up and asks. */
const MAX_RELOADS = 2;
function isOverlayMode(mode: string): mode is OverlayMode {
  return mode === 'normal' || mode === 'weak_magnet' || mode === 'strong_magnet';
}

const PERIODS: Record<ChartInterval, Period> = {
  '1m': { type: 'minute', span: 1 },
  '5m': { type: 'minute', span: 5 },
  '1h': { type: 'hour', span: 1 },
  '1d': { type: 'day', span: 1 },
};

const line = (color: string, style: SmoothLineStyle['style']): SmoothLineStyle => ({
  style,
  smooth: false,
  size: 1,
  dashedValue: [4, 3],
  color,
});

/** Deviations from the library defaults. MA, EMA and BOLL share the candle pane, where equal line colors would clash. */
const INDICATOR_OPTIONS: Partial<Record<IndicatorName, Omit<IndicatorCreate, 'name'>>> = {
  EMA: { styles: { lines: [line('#01c5c4', 'dashed'), line('#a3d955', 'dashed'), line('#d7dde6', 'dashed')] } },
  BOLL: { styles: { lines: [line('#7c8696', 'solid'), line('#7c8696', 'dashed'), line('#7c8696', 'solid')] } },
  RSI: { precision: 2 },
};

type FillMarkerData = { side: 'BUY' | 'SELL'; quantity: number };

let registered = false;

function registerExtensions(): void {
  if (registered) return;
  registered = true;

  registerLocale(LOCALE, {
    time: '시간',
    open: '시가',
    high: '고가',
    low: '저가',
    close: '종가',
    volume: '거래량',
    change: '변동',
    turnover: '거래대금',
    second: '초',
    minute: '분',
    hour: '시간',
    day: '일',
    week: '주',
    month: '월',
    year: '년',
  });

  // No built-in rectangle: two clicks span a box.
  registerOverlay({
    name: 'rect',
    totalStep: 3,
    needDefaultPointFigure: true,
    needDefaultXAxisFigure: true,
    needDefaultYAxisFigure: true,
    createPointFigures: ({ coordinates }) => {
      if (coordinates.length < 2) return [];
      const [a, b] = coordinates;
      return [
        {
          type: 'polygon',
          attrs: { coordinates: [a, { x: b.x, y: a.y }, b, { x: a.x, y: b.y }] },
          styles: { style: 'stroke_fill' },
        },
      ];
    },
  });

  // Buy (▲ under the fill price) / sell (▼ over it) marker for my fills.
  registerOverlay<FillMarkerData>({
    name: FILL_MARKER,
    totalStep: 2,
    lock: true,
    needDefaultPointFigure: false,
    needDefaultXAxisFigure: false,
    needDefaultYAxisFigure: false,
    createPointFigures: ({ overlay, coordinates }) => {
      const c = coordinates[0];
      if (!c) return [];
      const buy = overlay.extendData.side === 'BUY';
      const tip = buy ? c.y + 3 : c.y - 3;
      const base = buy ? c.y + 12 : c.y - 12;
      return [
        {
          type: 'polygon',
          attrs: { coordinates: [{ x: c.x, y: tip }, { x: c.x - 5, y: base }, { x: c.x + 5, y: base }] },
          styles: { style: 'fill', color: buy ? UP : DOWN },
          ignoreEvent: true,
        },
      ];
    },
  });
}

function toKLine(c: Candle): KLineData {
  return { timestamp: c.time * 1000, open: c.open, high: c.high, low: c.low, close: c.close, volume: c.volume };
}

/** Declared zLevel; a hovered overlay is temporarily raised to MAX_SAFE_INTEGER, which must not be persisted. */
function declaredZLevel(o: Overlay): number {
  if (o.zLevel !== Number.MAX_SAFE_INTEGER) return o.zLevel;
  const prev = 'getPrevZLevel' in o && typeof o.getPrevZLevel === 'function' ? o.getPrevZLevel() : undefined;
  return typeof prev === 'number' ? prev : 0;
}

function toSaved(o: Overlay): SavedOverlay {
  return {
    name: o.name,
    id: o.id,
    groupId: o.groupId,
    paneId: o.paneId,
    points: o.points.flatMap((p) =>
      typeof p.timestamp === 'number' && typeof p.value === 'number' ? [{ timestamp: p.timestamp, value: p.value }] : [],
    ),
    lock: o.lock,
    visible: o.visible,
    zLevel: declaredZLevel(o),
    mode: o.mode,
    styles: o.styles ?? null,
    extendData: o.extendData ?? null,
  };
}

type PickedTool = Pick<OverlayCreate, 'name' | 'extendData'>;
const toolOf = ({ name, extendData }: Overlay): PickedTool => ({ name, extendData });

/** Start (ms) of the last bar whose start is <= `ms`, or null when `ms` precedes all bars. */
function barStartAt(bars: readonly KLineData[], ms: number): number | null {
  let lo = 0;
  let hi = bars.length - 1;
  let found: number | null = null;
  while (lo <= hi) {
    const mid = (lo + hi) >> 1;
    if (bars[mid].timestamp <= ms) {
      found = bars[mid].timestamp;
      lo = mid + 1;
    } else {
      hi = mid - 1;
    }
  }
  return found;
}

export function createChart(container: HTMLElement, feed: CandleFeed, symbol: Ticker, initialInterval: ChartInterval): ChartAdapter {
  registerExtensions();
  const chart = init(container, { locale: LOCALE, timezone: 'Asia/Seoul', styles: 'dark' });
  if (!chart) throw new Error('KLineChart init failed');
  chart.setStyles({
    grid: { horizontal: { color: '#1a2029' }, vertical: { color: '#1a2029' } },
    candle: { bar: { upColor: UP, downColor: DOWN, upBorderColor: UP, downBorderColor: DOWN, upWickColor: UP, downWickColor: DOWN } },
  });

  let interval = initialInterval;
  /** Interval of the bars on the chart; null while there are none. */
  let shownInterval: ChartInterval | null = null;
  /** What viewedTime() was when bars were last on the chart. */
  let viewed: number | null = null;
  let destroyed = false;
  let loadGeneration = 0;
  let loadState: LoadState = { status: 'loading', older: false, error: null, complete: false, blank: true };
  let retry: (() => void) | null = null;
  /** Times everything was loaded again since older bars last fitted. */
  let reloads = 0;
  const loadListeners = new Set<(state: LoadState) => void>();
  let unsubscribeLive: (() => void) | null = null;
  let markers: readonly ChartMarker[] = [];
  // Drawings that are not on the chart (no bars, hidden indicator pane or unknown overlay name); saved back unchanged.
  let unrestored: SavedOverlay[] = [];
  /** The tool to go on with when there are bars again. */
  let heldTool: PickedTool | null = null;
  let selected: Overlay | null = null;
  let suppressDrawingEvents = false;
  // While a drawing is dragged as a whole, the library measures the distance in bar positions, and older bars would
  // shift those. They are put on the chart when the drag is over.
  let dragging = false;
  let afterDrag: (() => void) | null = null;
  const drawingListeners = new Set<(doc: DrawingsDoc) => void>();
  const selectionListeners = new Set<(selected: boolean) => void>();

  const isBlank = () => chart.getDataList().length === 0;

  const renderMarkers = () => {
    chart.removeOverlay({ groupId: FILLS_GROUP });
    const bars = chart.getDataList();
    if (bars.length === 0 || markers.length === 0) return;
    const overlays: OverlayCreate[] = [];
    for (const m of markers) {
      const timestamp = barStartAt(bars, m.time);
      if (timestamp === null) continue;
      const extendData: FillMarkerData = { side: m.side, quantity: m.quantity };
      overlays.push({ name: FILL_MARKER, groupId: FILLS_GROUP, lock: true, points: [{ timestamp, value: m.price }], extendData });
    }
    if (overlays.length > 0) chart.createOverlay(overlays);
  };

  const snapshot = (): DrawingsDoc => ({
    version: 2,
    overlays: [
      ...chart
        .getOverlays({ groupId: DRAWINGS_GROUP })
        .filter((o) => o.currentStep === OVERLAY_DRAW_FINISHED)
        .map(toSaved)
        .filter(isDrawable),
      ...unrestored,
    ],
  });

  const emitDrawings = () => {
    if (suppressDrawingEvents || destroyed) return;
    const doc = snapshot();
    for (const l of drawingListeners) l(doc);
  };

  /**
   * The selected drawing, or null while it is not on the chart: there are no bars, or its indicator pane is hidden. The
   * library keeps that selection and does not report it again when the drawing is back, so it is remembered here
   * instead of being cleared.
   */
  const visibleSelection = () => (selected !== null && !isBlank() && chart.getPaneOptions(selected.paneId) !== null ? selected : null);

  const notifySelection = () => {
    const hasSelection = visibleSelection() !== null;
    for (const l of selectionListeners) l(hasSelection);
  };

  const setSelected = (overlay: Overlay | null) => {
    if (selected?.id === overlay?.id) return;
    selected = overlay;
    notifySelection();
  };

  /** Removes a drawing that is not in the saved ones. */
  const discard = (id: string) => {
    suppressDrawingEvents = true;
    chart.removeOverlay({ id });
    suppressDrawingEvents = false;
  };

  const beginDrawing = (tool: PickedTool) => {
    if (isBlank()) {
      heldTool = tool;
      return;
    }
    chart.createOverlay({ ...tool, groupId: DRAWINGS_GROUP, ...drawingCallbacks });
  };

  const drawingCallbacks = {
    onDrawEnd: ({ overlay }: OverlayEvent<unknown>) => {
      const saved = toSaved(overlay);
      if (saved.points.length === overlay.points.length && isDrawable(saved)) {
        emitDrawings();
        return;
      }
      // A click on an axis has no time or no price, and a brush that was not moved shows nothing. Such a drawing cannot
      // be saved, so begin it again, after the library has dealt with the click: it still selects the drawing.
      queueMicrotask(() => {
        discard(overlay.id);
        beginDrawing(toolOf(overlay));
      });
    },
    onPressedMoveStart: () => {
      dragging = true;
    },
    onPressedMoveEnd: () => {
      dragging = false;
      emitDrawings();
      const show = afterDrag;
      afterDrag = null;
      show?.();
    },
    onRemoved: (e: OverlayEvent<unknown>) => {
      if (selected?.id === e.overlay.id) setSelected(null);
      // Fired before the overlay leaves the store; snapshot once removal has completed.
      if (!suppressDrawingEvents) queueMicrotask(emitDrawings);
    },
    onSelected: (e: OverlayEvent<unknown>) => setSelected(e.overlay),
    onDeselected: (e: OverlayEvent<unknown>) => {
      if (selected?.id === e.overlay.id) setSelected(null);
    },
  };

  const removeAllDrawings = () => {
    suppressDrawingEvents = true;
    chart.removeOverlay({ groupId: DRAWINGS_GROUP });
    suppressDrawingEvents = false;
    unrestored = [];
    setSelected(null);
  };

  /**
   * Drops a drawing whose first point is already on `paneId`. Once that pane is closed it cannot be finished, yet it
   * would keep taking every click on the chart. It was never saved, so the stored drawings do not change.
   */
  const cancelDrawingOn = (paneId: string) => {
    // Compare paneId here: the library's own pane filter also returns an unfinished drawing of any other pane.
    const drawing = chart.getOverlays({ groupId: DRAWINGS_GROUP }).find((o) => o.currentStep > OVERLAY_DRAW_START && o.paneId === paneId);
    if (drawing) discard(drawing.id);
  };

  const restoreDrawings = (overlays: readonly SavedOverlay[]) => {
    suppressDrawingEvents = true;
    unrestored = overlays.filter((saved) => {
      const paneId = saved.paneId || CANDLE_PANE;
      // The library would move a drawing of a missing pane onto the candles; keep it until its indicator is shown.
      if (isBlank() || chart.getPaneOptions(paneId) === null) return true;
      // Stored styles came from getOverlays() of this same library.
      const styles = saved.styles as DeepPartial<OverlayStyle> | null;
      const id = chart.createOverlay({
        name: saved.name,
        id: saved.id,
        groupId: DRAWINGS_GROUP,
        paneId,
        points: saved.points,
        lock: saved.lock,
        visible: saved.visible,
        zLevel: saved.zLevel,
        mode: isOverlayMode(saved.mode) ? saved.mode : 'normal',
        styles,
        extendData: saved.extendData,
        ...drawingCallbacks,
      });
      return id === null;
    });
    suppressDrawingEvents = false;
  };

  /**
   * Puts `bars` on the chart in place of those there. Without bars the library finds no time for a place on the chart,
   * and what is drawn or dragged there loses its points. So the drawings are taken off until there are bars again, and
   * one that is not finished then begins anew.
   */
  const replaceBars = (callback: DataLoaderGetBarsParams['callback'], bars: KLineData[], more: boolean) => {
    if (bars.length === 0) {
      const unfinished = chart.getOverlays({ groupId: DRAWINGS_GROUP }).find((o) => o.currentStep !== OVERLAY_DRAW_FINISHED);
      if (unfinished) heldTool = toolOf(unfinished);
      const { overlays } = snapshot();
      const kept = selected;
      removeAllDrawings();
      unrestored = overlays;
      selected = kept;
    }
    callback(bars, { forward: more });
    restoreDrawings(unrestored);
    notifySelection();
    if (heldTool !== null && !isBlank()) {
      const tool = heldTool;
      heldTool = null;
      beginDrawing(tool);
    }
  };

  const setLoadState = (next: Omit<LoadState, 'blank'>, blank = isBlank()) => {
    loadState = { ...next, blank };
    for (const l of loadListeners) l(loadState);
  };

  /** Start (ms) of the newest bar that is entirely in view, or null while the latest bar is in view. */
  const viewedTime = (): number | null => {
    const bars = chart.getDataList();
    // `to` is exclusive and counts one bar more than fits, unless the range ends with the latest bar.
    const { to } = chart.getVisibleRange();
    return to > 1 && to < bars.length ? bars[to - 2].timestamp : null;
  };

  /** The newest bars, and older ones as far back as `viewed` when a few pages reach it. */
  const loadUntil = async (isCurrent: () => boolean): Promise<BarPage> => {
    let page = await feed.load(interval);
    if (viewed === null || page.bars.length === 0) return page;
    const pageMs = (page.bars[page.bars.length - 1].time - page.bars[0].time) * 1000;
    if (page.bars[0].time * 1000 - viewed > CATCH_UP_PAGES * pageMs) return page;
    for (let i = 0; i < CATCH_UP_PAGES && page.more && page.bars[0].time * 1000 > viewed && isCurrent(); i++) {
      // The newest bars are here already; without the older ones the chart just starts at the latest bar.
      const older = await feed.loadOlder(interval, page.bars[0].time).catch(() => null);
      if (older === null) break;
      page = { bars: [...older.bars, ...page.bars], more: older.more };
    }
    return page;
  };

  const loadNewest = (callback: DataLoaderGetBarsParams['callback']) => {
    const generation = ++loadGeneration;
    const isCurrent = () => !destroyed && generation === loadGeneration;
    if (shownInterval !== null) viewed = viewedTime();
    dragging = false;
    afterDrag = null;
    // Bars of another interval must not pass for this one.
    const clearPrevious = () => {
      if (!isCurrent() || shownInterval === null || shownInterval === interval) return;
      shownInterval = null;
      replaceBars(callback, [], false);
      renderMarkers();
      setLoadState(loadState);
    };
    window.setTimeout(clearPrevious, PREVIOUS_BARS_MS);
    const attempt = async () => {
      setLoadState({ status: 'loading', older: false, error: null, complete: false });
      let page: BarPage;
      try {
        page = await loadUntil(isCurrent);
      } catch (error) {
        if (!isCurrent()) return;
        clearPrevious();
        retry = () => void attempt();
        setLoadState({ status: 'error', older: false, error, complete: false });
        return;
      }
      if (!isCurrent()) return;
      shownInterval = interval;
      // Before the callback, which asks for older bars at once when these do not fill the chart.
      setLoadState({ status: 'ready', older: false, error: null, complete: !page.more }, page.bars.length === 0);
      replaceBars(callback, page.bars.map(toKLine), page.more);
      const anchor = viewed === null ? null : barStartAt(chart.getDataList(), viewed);
      if (anchor !== null) chart.scrollToTimestamp(anchor);
      renderMarkers();
    };
    void attempt();
  };

  /**
   * Puts the bars before the first one in front. The library asks for them when the left edge comes into view and does
   * not ask again before `callback` is called, so there is one request at a time, and after a failure none until retry.
   * It keeps the place viewed.
   */
  const loadOlder = (before: number, callback: DataLoaderGetBarsParams['callback']) => {
    const generation = loadGeneration;
    const isCurrent = () => !destroyed && generation === loadGeneration;
    const attempt = async () => {
      setLoadState({ status: 'loading', older: true, error: null, complete: false });
      let page: BarPage | null;
      try {
        page = await feed.loadOlder(interval, before);
      } catch (error) {
        if (!isCurrent()) return;
        retry = () => void attempt();
        setLoadState({ status: 'error', older: true, error, complete: false });
        return;
      }
      if (!isCurrent()) return;
      if (page === null) {
        if (++reloads <= MAX_RELOADS) {
          chart.resetData();
          return;
        }
        retry = () => {
          reloads = 0;
          chart.resetData();
        };
        const error = new Error('과거 시세가 계속 바뀌어 이어 붙일 수 없습니다. 잠시 후 다시 시도해 주세요.');
        setLoadState({ status: 'error', older: true, error, complete: false });
        return;
      }
      reloads = 0;
      const { bars, more } = page;
      const show = () => {
        setLoadState({ status: 'ready', older: true, error: null, complete: !more });
        callback(bars.map(toKLine), { forward: more });
        renderMarkers();
      };
      if (dragging) afterDrag = show;
      else show();
    };
    void attempt();
  };

  // Bars that came complete with the first answer are never followed by a request for older ones, whose answer would say
  // that there are none. So say it when the user gets to the first bar.
  chart.subscribeAction('onScroll', () => {
    if (loadState.status !== 'ready' || !loadState.complete || loadState.older) return;
    if (chart.getVisibleRange().from === 0) setLoadState({ ...loadState, older: true });
  });

  chart.setSymbol({ ticker: symbol, pricePrecision: 2, volumePrecision: 0 });
  chart.setPeriod(PERIODS[interval]);
  chart.setDataLoader({
    getBars: ({ type, timestamp, callback }: DataLoaderGetBarsParams) => {
      // `forward` means older bars. Newer ones only arrive live, so `backward` is never offered.
      if (type === 'forward' && timestamp !== null) loadOlder(timestamp / 1000, callback);
      else if (type === 'init') loadNewest(callback);
    },
    subscribeBar: ({ callback }: DataLoaderSubscribeBarParams) => {
      unsubscribeLive?.();
      unsubscribeLive = feed.subscribe(interval, (bar) => {
        // Until the bars of a new interval are all here, the chart has none or still those of the previous one.
        if (shownInterval === interval) callback(toKLine(bar));
      });
    },
    unsubscribeBar: () => {
      unsubscribeLive?.();
      unsubscribeLive = null;
    },
  });

  return {
    setInterval(next) {
      if (next === interval) return;
      interval = next;
      chart.setPeriod(PERIODS[next]);
    },
    onLoadChange(cb) {
      loadListeners.add(cb);
      cb(loadState);
      return () => loadListeners.delete(cb);
    },
    retryLoad() {
      const again = retry;
      retry = null;
      again?.();
    },
    setIndicators(names) {
      INDICATORS.forEach(({ name, subPane }, index) => {
        // Pane ids are stored in saved drawings.
        const paneId = subPane ? `${name.toLowerCase()}_pane` : CANDLE_PANE;
        const shown = chart.getIndicators({ paneId, name }).length > 0;
        if (names.includes(name) === shown) return;
        if (shown) {
          if (subPane) cancelDrawingOn(paneId);
          chart.removeIndicator({ paneId, name });
          return;
        }
        // zLevel keeps the legend order independent of the order they were switched on.
        chart.createIndicator({ ...INDICATOR_OPTIONS[name], name, paneId, zLevel: index }, true);
        // The candle pane has order 0.
        if (subPane) chart.setPaneOptions({ id: paneId, height: SUB_PANE_HEIGHT, order: index });
      });
      if (unrestored.length > 0) restoreDrawings(unrestored);
      notifySelection();
    },
    setMarkers(next) {
      markers = next;
      renderMarkers();
    },
    startDrawing(tool: DrawingTool, text?: string) {
      beginDrawing(tool === 'simpleAnnotation' ? { name: tool, extendData: text ?? '' } : { name: tool });
    },
    removeSelectedDrawing() {
      const overlay = visibleSelection();
      if (overlay === null) return false;
      chart.removeOverlay({ id: overlay.id });
      return true;
    },
    clearDrawings() {
      removeAllDrawings();
      emitDrawings();
    },
    loadDrawings(doc) {
      removeAllDrawings();
      restoreDrawings(doc.overlays);
    },
    saveDrawings: snapshot,
    onDrawingsChange(cb) {
      drawingListeners.add(cb);
      return () => drawingListeners.delete(cb);
    },
    onSelectionChange(cb) {
      selectionListeners.add(cb);
      return () => selectionListeners.delete(cb);
    },
    resize() {
      chart.resize();
    },
    scrollToLatest() {
      chart.scrollToRealTime();
    },
    destroy() {
      destroyed = true;
      suppressDrawingEvents = true;
      loadListeners.clear();
      drawingListeners.clear();
      selectionListeners.clear();
      unsubscribeLive?.();
      unsubscribeLive = null;
      dispose(container);
    },
  };
}
