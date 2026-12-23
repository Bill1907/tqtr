import { SYMBOLS, type Ticker } from '../../lib/symbols';

type Props = { symbol: Ticker; onChange: (symbol: Ticker) => void };

/** Chooses the symbol of the whole trade page. */
export function SymbolTabs({ symbol, onChange }: Props) {
  return (
    <div className="seg symbol-tabs" role="group" aria-label="종목">
      {SYMBOLS.map((s) => (
        <button key={s} type="button" className={s === symbol ? 'active' : ''} aria-pressed={s === symbol} onClick={() => onChange(s)}>
          {s}
        </button>
      ))}
    </div>
  );
}
