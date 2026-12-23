const usd = new Intl.NumberFormat('en-US', { minimumFractionDigits: 2, maximumFractionDigits: 2 });
const qty = new Intl.NumberFormat('en-US', { maximumFractionDigits: 6 });
const price4 = new Intl.NumberFormat('en-US', { minimumFractionDigits: 4, maximumFractionDigits: 4 });
const pct = new Intl.NumberFormat('en-US', { minimumFractionDigits: 2, maximumFractionDigits: 2 });

const kstDateTime = new Intl.DateTimeFormat('sv-SE', {
  timeZone: 'Asia/Seoul',
  year: 'numeric',
  month: '2-digit',
  day: '2-digit',
  hour: '2-digit',
  minute: '2-digit',
  second: '2-digit',
  hourCycle: 'h23',
});
const kstTime = new Intl.DateTimeFormat('en-GB', {
  timeZone: 'Asia/Seoul',
  hour: '2-digit',
  minute: '2-digit',
  second: '2-digit',
  hourCycle: 'h23',
});
const kstDate = new Intl.DateTimeFormat('sv-SE', { timeZone: 'Asia/Seoul', year: 'numeric', month: '2-digit', day: '2-digit' });

const DASH = '—';

/** `$1,234.56` (absolute formatting, sign kept). */
export function fmtUsd(n: number | null | undefined): string {
  if (n === null || n === undefined || !Number.isFinite(n)) return DASH;
  return n < 0 ? `-$${usd.format(-n)}` : `$${usd.format(n)}`;
}

/** `+$12.34` / `-$12.34` / `$0.00`. */
export function fmtSignedUsd(n: number | null | undefined): string {
  if (n === null || n === undefined || !Number.isFinite(n)) return DASH;
  if (n > 0) return `+$${usd.format(n)}`;
  if (n < 0) return `-$${usd.format(-n)}`;
  return `$${usd.format(0)}`;
}

/** US tick precision: 2 decimals at/above $1, 4 below. */
export function priceDigits(price: number): 2 | 4 {
  return Math.abs(price) >= 1 ? 2 : 4;
}

export function fmtPrice(n: number | null | undefined): string {
  if (n === null || n === undefined || !Number.isFinite(n)) return DASH;
  return priceDigits(n) === 2 ? usd.format(n) : price4.format(n);
}

export function fmtQty(n: number | null | undefined): string {
  if (n === null || n === undefined || !Number.isFinite(n)) return DASH;
  return qty.format(n);
}

/** Quantity for narrow columns: `12,345`, and `1.23M` from a million. */
export function fmtVolume(n: number): string {
  return n >= 1_000_000 ? `${(n / 1_000_000).toFixed(2)}M` : fmtQty(n);
}

/** Fraction (0.1234) → `12.34%`; `signed` adds a leading `+` for positives. */
export function fmtPct(fraction: number | null | undefined, signed = false): string {
  if (fraction === null || fraction === undefined || !Number.isFinite(fraction)) return DASH;
  const v = fraction * 100;
  return `${signed && v > 0 ? '+' : ''}${pct.format(v)}%`;
}

export function fmtRatio(n: number | null | undefined): string {
  if (n === null || n === undefined || !Number.isFinite(n)) return DASH;
  return pct.format(n);
}

/** `2026-12-16 21:30:05` in KST. */
export function fmtKst(ms: number | null | undefined): string {
  if (ms === null || ms === undefined) return DASH;
  return kstDateTime.format(ms);
}

/** `21:30:05` in KST. */
export function fmtKstTime(ms: number | null | undefined): string {
  if (ms === null || ms === undefined) return DASH;
  return kstTime.format(ms);
}

/** `2026-12-16` in KST. */
export function fmtKstDate(ms: number | null | undefined): string {
  if (ms === null || ms === undefined) return DASH;
  return kstDate.format(ms);
}

/** `3일 4시간` / `2시간 5분` / `12분`: the two largest units. */
export function fmtDuration(ms: number | null | undefined): string {
  if (ms === null || ms === undefined || !Number.isFinite(ms)) return DASH;
  const minutes = Math.round(ms / 60_000);
  if (minutes < 1) return '1분 미만';
  if (minutes < 60) return `${minutes}분`;
  const [big, small, bigUnit, smallUnit] =
    minutes < 1440
      ? [Math.floor(minutes / 60), minutes % 60, '시간', '분']
      : [Math.floor(minutes / 1440), Math.floor((minutes % 1440) / 60), '일', '시간'];
  return small > 0 ? `${big}${bigUnit} ${small}${smallUnit}` : `${big}${bigUnit}`;
}

/** CSS class for a signed P&L value. */
export function pnlClass(n: number | null | undefined): string {
  if (n === null || n === undefined || n === 0) return 'flat';
  return n > 0 ? 'pos' : 'neg';
}
