import { fmtPct, fmtSignedUsd, pnlClass } from '../lib/format';

export function Pnl({ value, rate }: { value: number | null | undefined; rate?: number | null }) {
  return (
    <span className={pnlClass(value)}>
      {fmtSignedUsd(value)}
      {rate !== undefined && rate !== null ? ` (${fmtPct(rate, true)})` : ''}
    </span>
  );
}
