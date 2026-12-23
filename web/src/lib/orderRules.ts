// Client-side mirror of DESIGN.md §9 for immediate feedback. The server re-validates every order.

import type { OrderType, Side } from '../api/types';

export const MAX_QUANTITY = 100_000;

const DECIMAL = /^\d+(\.\d+)?$/;

/** Number of significant fraction digits (`45.10` → 1). */
function fractionDigits(s: string): number {
  const dot = s.indexOf('.');
  return dot < 0 ? 0 : s.slice(dot + 1).replace(/0+$/, '').length;
}

export function validateQuantity(raw: string, side: Side, orderType: OrderType): string | undefined {
  const s = raw.trim();
  if (!s) return '수량을 입력하세요.';
  if (!DECIMAL.test(s)) return '수량은 숫자로 입력하세요.';
  const n = Number(s);
  if (!(n > 0)) return '수량은 0보다 커야 합니다.';
  if (fractionDigits(s) > 0 && !(side === 'SELL' && orderType === 'MARKET')) {
    return '수량은 정수만 가능합니다 (소수점은 시장가 매도만 허용).';
  }
  if (n > MAX_QUANTITY) return `수량은 ${MAX_QUANTITY.toLocaleString('en-US')}주 이하만 가능합니다.`;
  return undefined;
}

/** LIMIT price rule; MARKET orders carry no price. */
export function validatePrice(raw: string, orderType: OrderType): string | undefined {
  if (orderType === 'MARKET') return undefined;
  const s = raw.trim();
  if (!s) return '지정가 주문은 가격을 입력하세요.';
  if (!DECIMAL.test(s)) return '가격은 숫자로 입력하세요.';
  const n = Number(s);
  if (!(n > 0)) return '가격은 0보다 커야 합니다.';
  const digits = fractionDigits(s);
  if (n >= 1 && digits > 2) return '$1 이상은 소수 2자리까지 입력할 수 있습니다.';
  if (n < 1 && digits > 4) return '$1 미만은 소수 4자리까지 입력할 수 있습니다.';
  return undefined;
}

/** Price string suitable for the price input (tick precision). */
export function priceInput(n: number): string {
  return n >= 1 ? n.toFixed(2) : n.toFixed(4);
}
