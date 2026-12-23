/** Every symbol the service handles (DESIGN.md §9). */
export const SYMBOLS = ['TQQQ', 'QQQ', 'SQQQ'] as const;

export type Ticker = (typeof SYMBOLS)[number];

/** One symbol, or all of them added up. */
export type Scope = Ticker | 'ALL';

/** What data without a symbol is about: servers from before QQQ and SQQQ know nothing else. */
export const DEFAULT_SYMBOL: Ticker = 'TQQQ';

const STORAGE_KEY = 'tqtr.symbol';

/** The symbol viewed last on this device. */
export function rememberedSymbol(): Ticker {
  try {
    const stored = window.localStorage.getItem(STORAGE_KEY);
    return SYMBOLS.find((s) => s === stored) ?? DEFAULT_SYMBOL;
  } catch {
    return DEFAULT_SYMBOL; // storage is blocked
  }
}

export function rememberSymbol(symbol: Ticker): void {
  try {
    window.localStorage.setItem(STORAGE_KEY, symbol);
  } catch {
    // Storage is blocked: the next visit starts with the default symbol.
  }
}
