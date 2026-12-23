import { useState, type ReactNode } from 'react';
import { useHoldings, useStats, useSync } from '../api/queries';
import type { PeriodStats, Stats, StatsPeriod, TradeRecord } from '../api/types';
import { ErrorText } from '../components/ErrorText';
import { Pnl } from '../components/Pnl';
import { fmtDuration, fmtKst, fmtKstDate, fmtPct, fmtPrice, fmtQty, fmtRatio, fmtSignedUsd, fmtUsd, pnlClass } from '../lib/format';
import { SYMBOLS, type Scope } from '../lib/symbols';

const TAX_NOTE = '세무용이 아닙니다. 이동평균단가 기준, 매도 체결마다 1건, USD, 환율·세금 미반영.';

const PERIODS: readonly { key: StatsPeriod; label: string }[] = [
  { key: '1w', label: '1주' },
  { key: '1m', label: '1개월' },
  { key: '3m', label: '3개월' },
  { key: 'ytd', label: '올해' },
  { key: 'all', label: '전체' },
];

const SCOPES: readonly { key: Scope; label: string }[] = [
  { key: 'ALL', label: '세 종목 합계' },
  ...SYMBOLS.map((s) => ({ key: s, label: s })),
];

function Kpi({ label, children }: { label: string; children: ReactNode }) {
  return (
    <div className="kpi">
      <div className="kpi-label">{label}</div>
      <div className="kpi-value">{children}</div>
    </div>
  );
}

function TradeKpi({ trade }: { trade: TradeRecord | null }) {
  if (!trade) return <>—</>;
  return (
    <>
      <Pnl value={trade.pnl} />
      <div className="kpi-sub">
        {trade.symbol} · {fmtKst(trade.time)} · {fmtQty(trade.quantity)}주 @ {fmtPrice(trade.price)}
      </div>
    </>
  );
}

function DrawdownKpi({ drawdown }: { drawdown: PeriodStats['maxDrawdown'] }) {
  if (!drawdown) return <>—</>;
  return (
    <>
      <Pnl value={-drawdown.amount} />
      {drawdown.troughTime !== null && (
        <div className="kpi-sub">
          {drawdown.peakTime === null ? '기간 시작' : fmtKstDate(drawdown.peakTime)} → {fmtKstDate(drawdown.troughTime)}
        </div>
      )}
    </>
  );
}

function PnlBars({ rows }: { rows: { key: string; pnl: number; trades: number }[] }) {
  const max = rows.reduce((m, r) => Math.max(m, Math.abs(r.pnl)), 0) || 1;
  if (rows.length === 0) return <div className="muted pad">기록이 없습니다.</div>;
  return (
    <table className="table compact">
      <tbody>
        {rows.map((r) => (
          <tr key={r.key}>
            <td className="muted">{r.key}</td>
            <td className="num">
              <span className={pnlClass(r.pnl)}>{fmtSignedUsd(r.pnl)}</span>
            </td>
            <td className="bar-cell">
              <span className={`pnl-bar ${pnlClass(r.pnl)}`} style={{ width: `${(Math.abs(r.pnl) / max) * 100}%` }} />
            </td>
            <td className="num muted">{r.trades}건</td>
          </tr>
        ))}
      </tbody>
    </table>
  );
}

/** Curve points of a period, starting from 0 at the period start (the same curve `maxDrawdown` is measured on). */
function curveSince(points: Stats['equityCurve'], from: number | null): Stats['equityCurve'] {
  if (from === null) return points;
  const first = points.findIndex((p) => p.time >= from);
  if (first === -1) return [];
  const base = first === 0 ? 0 : points[first - 1].cumulative;
  return points.slice(first).map((p) => ({ time: p.time, cumulative: p.cumulative - base }));
}

const CURVE_W = 600;
const CURVE_H = 160;

/** Cumulative realized P&L per sell fill, as a plain SVG polyline with a zero baseline. */
function EquityCurve({ points }: { points: Stats['equityCurve'] }) {
  if (points.length < 2) return <div className="muted pad">매도 체결이 2건 이상이면 표시됩니다.</div>;
  let minV = 0;
  let maxV = 0;
  for (const p of points) {
    if (p.cumulative < minV) minV = p.cumulative;
    if (p.cumulative > maxV) maxV = p.cumulative;
  }
  const span = maxV - minV || 1;
  const t0 = points[0].time;
  const tSpan = points[points.length - 1].time - t0 || 1;
  const x = (t: number) => ((t - t0) / tSpan) * CURVE_W;
  const y = (v: number) => CURVE_H - ((v - minV) / span) * CURVE_H;
  const path = points.map((p) => `${x(p.time).toFixed(1)},${y(p.cumulative).toFixed(1)}`).join(' ');
  const last = points[points.length - 1];
  return (
    <div className="equity">
      <svg viewBox={`0 0 ${CURVE_W} ${CURVE_H}`} preserveAspectRatio="none" className="equity-svg">
        <line x1={0} x2={CURVE_W} y1={y(0)} y2={y(0)} className="equity-zero" />
        <polyline points={path} className={`equity-line ${pnlClass(last.cumulative)}`} vectorEffect="non-scaling-stroke" />
      </svg>
      <div className="equity-axis muted">
        <span>{fmtKst(t0)}</span>
        <span>
          최고 {fmtSignedUsd(maxV)} · 최저 {fmtSignedUsd(minV)}
        </span>
        <span>{fmtKst(last.time)}</span>
      </div>
    </div>
  );
}

export function DashboardPage() {
  const [scope, setScope] = useState<Scope>('ALL');
  const stats = useStats(scope);
  const holdings = useHoldings(30_000);
  const sync = useSync();
  const [period, setPeriod] = useState<StatsPeriod>('all');
  const s = stats.data;
  const p = s?.periods[period];
  const from = p?.from ?? null;
  const fromDate = from === null ? '' : fmtKstDate(from);
  const periodLabel = PERIODS.find((x) => x.key === period)?.label;
  const scopeLabel = SCOPES.find((x) => x.key === scope)?.label;
  const held = holdings.data?.positions.filter((h) => scope === 'ALL' || h.symbol === scope);
  const recorded = s?.positions.filter((x) => x.quantity > 0) ?? [];
  const unmatched = s?.positions.filter((x) => x.unmatchedSellQuantity > 0) ?? [];

  return (
    <div className="page dashboard">
      <section className="panel">
        <div className="panel-title">
          동기화
          <span className="muted"> · 마지막 동기화 {fmtKst(sync.data?.lastSyncAt ?? s?.lastSyncAt ?? null)}</span>
        </div>
        <div className="row">
          <button type="button" className="btn" disabled={sync.isPending} onClick={() => sync.mutate()}>
            {sync.isPending ? '동기화 중…' : '동기화'}
          </button>
          {sync.data && (
            <span className="ok-text">
              주문 {sync.data.orders}건 확인, 신규 체결 {sync.data.newFills}건
            </span>
          )}
          <ErrorText error={sync.error} />
        </div>
        <p className="note">{TAX_NOTE}</p>
      </section>

      <div className="toolbar">
        <div className="seg" role="group" aria-label="종목">
          {SCOPES.map((x) => (
            <button
              key={x.key}
              type="button"
              className={x.key === scope ? 'active' : ''}
              aria-pressed={x.key === scope}
              onClick={() => setScope(x.key)}
            >
              {x.label}
            </button>
          ))}
        </div>
        {stats.isPending && <span className="muted">불러오는 중…</span>}
      </div>

      <ErrorText error={stats.error} />
      {unmatched.length > 0 && (
        <div className="banner banner-warn">
          기록 이전 보유분 매도 {unmatched.map((x) => `${x.symbol} ${fmtQty(x.unmatchedSellQuantity)}주`).join(', ')}는 원가를 알 수
          없어 손익에서 제외했습니다.
        </div>
      )}

      {p && (
        <>
          <div className="toolbar">
            <div className="seg" role="group" aria-label="집계 기간">
              {PERIODS.map((x) => (
                <button
                  key={x.key}
                  type="button"
                  className={x.key === period ? 'active' : ''}
                  aria-pressed={x.key === period}
                  onClick={() => setPeriod(x.key)}
                >
                  {x.label}
                </button>
              ))}
            </div>
            <span className="muted">{from === null ? '전체 기간' : `${fromDate} 00:00 (KST)부터`}</span>
          </div>

          <section className="kpis">
            <Kpi label="실현손익">
              <Pnl value={p.totalRealized} />
            </Kpi>
            <Kpi label="승률">
              {fmtPct(p.winRate)}
              <div className="kpi-sub">
                {p.wins}승 {p.losses}패 / {p.tradeCount}건
              </div>
            </Kpi>
            <Kpi label="최대 낙폭">
              <DrawdownKpi drawdown={p.maxDrawdown} />
            </Kpi>
            <Kpi label="평균 보유 시간">{fmtDuration(p.avgHoldingMs)}</Kpi>
            <Kpi label="평균 이익">
              <Pnl value={p.avgWin} />
            </Kpi>
            <Kpi label="평균 손실">
              <Pnl value={p.avgLoss} />
            </Kpi>
            <Kpi label="손익비">{fmtRatio(p.payoffRatio)}</Kpi>
            <Kpi label="최대 이익 거래">
              <TradeKpi trade={p.maxWin} />
            </Kpi>
            <Kpi label="최대 손실 거래">
              <TradeKpi trade={p.maxLoss} />
            </Kpi>
          </section>
          <p className="muted small kpi-notes">
            최대 낙폭: 선택한 기간의 누적 실현손익 곡선(0에서 시작)이 그때까지의 최고점에서 가장 크게 내려간 금액. 보유 중 평가손익은
            포함하지 않습니다.{scope === 'ALL' && ' 합계는 세 종목의 매도를 시간순으로 더한 곡선에서 잽니다.'}
            <br />
            평균 보유 시간: 매도 시각에서 평균 매수 시각(평균단가처럼 매수 수량으로 이동평균)을 뺀 값의 매도 수량 가중평균. 장이 닫힌
            시간도 포함합니다.{scope === 'ALL' && ' 합계는 종목별 평균을 매도한 주식의 매수금액으로 가중평균합니다.'}
          </p>
        </>
      )}

      <div className="dash-grid">
        <section className="panel">
          <div className="panel-title">현재 보유 (토스 실시간)</div>
          <ErrorText error={holdings.error} />
          {held?.length === 0 && <div className="muted pad">보유 중인 {scope === 'ALL' ? '종목이' : `${scope}가`} 없습니다.</div>}
          {held && held.length > 0 && (
            <div className="table-scroll short">
              <table className="table">
                <thead>
                  <tr>
                    <th>종목</th>
                    <th className="num">수량</th>
                    <th className="num">평균단가</th>
                    <th className="num">현재가</th>
                    <th className="num">평가금액</th>
                    <th className="num">평가손익</th>
                    <th className="num">비용 차감</th>
                  </tr>
                </thead>
                <tbody>
                  {held.map((h) => (
                    <tr key={h.symbol}>
                      <td>
                        <strong>{h.symbol}</strong>
                      </td>
                      <td className="num">{fmtQty(h.quantity)}</td>
                      <td className="num">{fmtUsd(h.averagePrice)}</td>
                      <td className="num">{fmtUsd(h.lastPrice)}</td>
                      <td className="num">{fmtUsd(h.marketValue)}</td>
                      <td className="num">
                        <Pnl value={h.unrealizedPnl} rate={h.unrealizedPnlRate} />
                      </td>
                      <td className="num">
                        <Pnl value={h.unrealizedPnlAfterCost} />
                      </td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          )}
          {s && (
            <p className="muted small">
              기록된 체결 기준 보유:{' '}
              {recorded.length === 0
                ? '없음'
                : recorded.map((x) => `${x.symbol} ${fmtQty(x.quantity)}주 (평균단가 ${fmtUsd(x.averagePrice)})`).join(' · ')}
            </p>
          )}
        </section>

        <section className="panel">
          <div className="panel-title">
            손익 곡선 ({scopeLabel}, 누적 실현손익, {periodLabel})
          </div>
          {s && <EquityCurve points={curveSince(s.equityCurve, from)} />}
        </section>

        <section className="panel">
          <div className="panel-title">
            일별 실현손익 ({scopeLabel}, KST, {periodLabel})
          </div>
          {s && (
            <div className="table-scroll short">
              <PnlBars
                rows={s.daily
                  .filter((d) => d.date >= fromDate)
                  .reverse()
                  .map((d) => ({ key: d.date, pnl: d.pnl, trades: d.trades }))}
              />
            </div>
          )}
        </section>

        <section className="panel">
          <div className="panel-title">월별 실현손익 ({scopeLabel}, KST, 전체 기간)</div>
          {s && (
            <div className="table-scroll short">
              <PnlBars rows={[...s.monthly].reverse().map((m) => ({ key: m.month, pnl: m.pnl, trades: m.trades }))} />
            </div>
          )}
        </section>
      </div>

      {s && (
        <section className="panel">
          <div className="panel-title">최근 거래 ({scopeLabel}, 매도 체결)</div>
          <div className="table-scroll short">
            <table className="table">
              <thead>
                <tr>
                  <th>시각</th>
                  <th>종목</th>
                  <th className="num">수량</th>
                  <th className="num">매도가</th>
                  <th className="num">평균단가</th>
                  <th className="num">실현손익</th>
                </tr>
              </thead>
              <tbody>
                {s.trades.map((t) => (
                  <tr key={`${t.orderId}-${t.time}`}>
                    <td className="muted">{fmtKst(t.time)}</td>
                    <td>
                      <strong>{t.symbol}</strong>
                    </td>
                    <td className="num">{fmtQty(t.quantity)}</td>
                    <td className="num">{fmtPrice(t.price)}</td>
                    <td className="num">{fmtPrice(t.averageCost)}</td>
                    <td className="num">
                      <Pnl value={t.pnl} />
                    </td>
                  </tr>
                ))}
                {s.trades.length === 0 && (
                  <tr>
                    <td colSpan={6} className="muted center">
                      매도 체결이 없습니다.
                    </td>
                  </tr>
                )}
              </tbody>
            </table>
          </div>
          <p className="muted small">기준 시각 {fmtKst(s.asOf)}</p>
        </section>
      )}
    </div>
  );
}
