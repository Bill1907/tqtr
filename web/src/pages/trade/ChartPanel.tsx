import { useEffect, useMemo, useRef, useState } from 'react';
import { useQueryClient } from '@tanstack/react-query';
import { candlesQuery, useDrawings, useFills, useSaveDrawings, useSaveUi, useSettings, useUi } from '../../api/queries';
import type { Candle } from '../../api/types';
import {
  CandleChart,
  DRAWING_TOOLS,
  INDICATORS,
  parseDrawingsDoc,
  parseIndicators,
  type CandleFeed,
  type ChartAdapter,
  type DrawingsDoc,
  type DrawingTool,
  type IndicatorName,
  type LoadState,
} from '../../chart';
import { ErrorText } from '../../components/ErrorText';
import { INTERVALS, INTERVAL_ORDER, mergeTrade, type ChartInterval } from '../../lib/candles';
import type { Ticker } from '../../lib/symbols';
import { subscribeTrades } from '../../realtime/store';

const SAVE_DEBOUNCE_MS = 800;

/** Lies over the chart, so that it appears and goes without moving anything. */
function LoadNote({ state, onRetry }: { state: LoadState; onRetry: () => void }) {
  if (state.status === 'loading') return <div className="chart-note muted">{state.older ? '이전 봉 불러오는 중…' : '불러오는 중…'}</div>;
  if (state.status === 'error') {
    return (
      <div className="chart-note" role="alert">
        <span>{state.older ? '이전 봉을 불러오지 못했습니다.' : '차트를 불러오지 못했습니다.'}</span>
        <ErrorText error={state.error} />
        <button type="button" className="btn btn-sm" onClick={onRetry}>
          다시 시도
        </button>
      </div>
    );
  }
  return state.older && state.complete ? <div className="chart-note fading muted">가장 오래된 봉까지 불러왔습니다.</div> : null;
}

type Props = {
  /** Must not change: a chart instance, its bars and its drawings belong to one symbol. */
  symbol: Ticker;
  interval: ChartInterval;
  onIntervalChange: (interval: ChartInterval) => void;
};

export function ChartPanel({ symbol, interval: chartInterval, onIntervalChange }: Props) {
  const qc = useQueryClient();
  const [adapter, setAdapter] = useState<ChartAdapter | null>(null);
  const [loadState, setLoadState] = useState<LoadState | null>(null);
  const [hasSelection, setHasSelection] = useState(false);

  const fillsQ = useFills();
  const drawingsQ = useDrawings(symbol);
  const saveDrawings = useSaveDrawings(symbol);

  const feed = useMemo<CandleFeed>(() => {
    // The newest bar of `liveInterval`, which live trades extend; empty until it is loaded.
    let live: Candle[] = [];
    let liveInterval: ChartInterval | null = null;
    let revision = 0;
    let latestLoad = 0;
    return {
      async load(interval) {
        const id = ++latestLoad;
        live = [];
        const res = await qc.fetchQuery(candlesQuery(symbol, interval));
        // The chart drops this answer when it has asked for another interval since.
        if (id === latestLoad) {
          live = res.candles.slice(-1).map((c) => ({ ...c }));
          liveInterval = interval;
          revision = res.revision;
        }
        return { bars: res.candles, more: res.more };
      },
      async loadOlder(interval, before) {
        const res = await qc.fetchQuery(candlesQuery(symbol, interval, before));
        return res.revision === revision ? { bars: res.candles, more: res.more } : null;
      },
      subscribe(interval, onBar) {
        const seconds = INTERVALS[interval].seconds;
        return subscribeTrades(symbol, (t) => {
          if (liveInterval !== interval || live.length === 0) return;
          const bar = mergeTrade(live, t, seconds);
          if (bar) onBar(bar);
        });
      },
    };
  }, [qc, symbol]);

  useEffect(() => adapter?.onLoadChange(setLoadState), [adapter]);

  // --- indicators: stored as `ui.chartIndicators` in the user settings (DESIGN.md §5) ---

  const settingsQ = useSettings();
  const saveUi = useSaveUi();
  const storedIndicators = useUi()?.chartIndicators;
  // None until the stored choice is known, so the default set does not flash first.
  const indicators = useMemo(
    () => (settingsQ.isPending ? [] : parseIndicators(storedIndicators)),
    [settingsQ.isPending, storedIndicators],
  );
  // Saves only this one switch, so indicators switched in another window are kept.
  const toggleIndicator = (name: IndicatorName) => {
    const show = !indicators.includes(name);
    saveUi.save((ui) => {
      const others = parseIndicators(ui.chartIndicators).filter((n) => n !== name);
      return { chartIndicators: show ? [...others, name] : others };
    });
  };

  // My fills as buy/sell markers.
  useEffect(() => {
    const fills = (fillsQ.data?.fills ?? []).filter((f) => f.symbol === symbol);
    adapter?.setMarkers(fills.map((f) => ({ time: f.time, side: f.side, price: f.price, quantity: f.quantity })));
  }, [adapter, symbol, fillsQ.data]);

  // --- drawings: restore once per chart instance, debounce-save user edits ---

  const pendingDocRef = useRef<DrawingsDoc | null>(null);
  const saveTimerRef = useRef(0);
  const mutateRef = useRef(saveDrawings.mutate);
  mutateRef.current = saveDrawings.mutate;

  const flushSaveRef = useRef(() => {
    window.clearTimeout(saveTimerRef.current);
    const doc = pendingDocRef.current;
    pendingDocRef.current = null;
    if (doc) mutateRef.current(doc);
  });

  useEffect(() => {
    const flush = flushSaveRef.current;
    return flush;
  }, []);

  useEffect(() => {
    if (!adapter) return;
    const offDrawings = adapter.onDrawingsChange((doc) => {
      pendingDocRef.current = doc;
      window.clearTimeout(saveTimerRef.current);
      saveTimerRef.current = window.setTimeout(flushSaveRef.current, SAVE_DEBOUNCE_MS);
    });
    const offSelection = adapter.onSelectionChange(setHasSelection);
    return () => {
      offDrawings();
      offSelection();
      setHasSelection(false);
    };
  }, [adapter]);

  const restoredForRef = useRef<ChartAdapter | null>(null);
  useEffect(() => {
    if (!adapter || !drawingsQ.data || restoredForRef.current === adapter) return;
    restoredForRef.current = adapter;
    adapter.loadDrawings(parseDrawingsDoc(drawingsQ.data.data));
  }, [adapter, drawingsQ.data]);

  // Drawing is only allowed after the saved drawings are restored, so a save never clobbers them, and with bars to draw on.
  const canDraw = adapter !== null && drawingsQ.isSuccess && loadState !== null && !loadState.blank;

  const startTool = (tool: DrawingTool) => {
    if (!adapter) return;
    if (tool === 'simpleAnnotation') {
      const text = window.prompt('주석 내용');
      if (text === null) return;
      adapter.startDrawing(tool, text);
      return;
    }
    adapter.startDrawing(tool);
  };

  return (
    <div className="chart-panel">
      <div className="toolbar">
        <div className="seg">
          {INTERVAL_ORDER.map((iv) => (
            <button key={iv} type="button" className={iv === chartInterval ? 'active' : ''} onClick={() => onIntervalChange(iv)}>
              {INTERVALS[iv].label}
            </button>
          ))}
        </div>
        <button type="button" className="btn btn-sm" disabled={!adapter} onClick={() => adapter?.scrollToLatest()}>
          최신
        </button>
        <div className="toolbar" role="group" aria-label="보조지표">
          {INDICATORS.map((i) => {
            const on = indicators.includes(i.name);
            return (
              <button
                key={i.name}
                type="button"
                className={`btn btn-sm ${on ? 'active' : ''}`}
                aria-pressed={on}
                title={i.title}
                disabled={!settingsQ.isSuccess}
                onClick={() => toggleIndicator(i.name)}
              >
                {i.label}
              </button>
            );
          })}
        </div>
        {saveDrawings.isPending && <span className="muted">작도 저장 중…</span>}
      </div>
      <div className="toolbar tools">
        {DRAWING_TOOLS.map((t) => (
          <button key={t.name} type="button" className="btn btn-sm" disabled={!canDraw} onClick={() => startTool(t.name)}>
            {t.label}
          </button>
        ))}
        <button
          type="button"
          className="btn btn-sm"
          disabled={!canDraw || !hasSelection}
          title="차트에서 작도를 클릭해 선택한 뒤 삭제합니다"
          onClick={() => adapter?.removeSelectedDrawing()}
        >
          선택 삭제
        </button>
        <button
          type="button"
          className="btn btn-sm btn-danger"
          disabled={!canDraw}
          onClick={() => {
            if (window.confirm('모든 작도를 삭제할까요?')) adapter?.clearDrawings();
          }}
        >
          전체 삭제
        </button>
      </div>
      <ErrorText error={drawingsQ.error} />
      <ErrorText error={settingsQ.error} />
      <ErrorText error={saveUi.error} />
      <CandleChart symbol={symbol} feed={feed} interval={chartInterval} indicators={indicators} onReady={setAdapter} />
      {loadState && <LoadNote state={loadState} onRetry={() => adapter?.retryLoad()} />}
    </div>
  );
}
