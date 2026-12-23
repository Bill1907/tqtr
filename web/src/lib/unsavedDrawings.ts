// Drawings whose last save failed. They are kept apart from the chart panel, because leaving a symbol saves what was drawn
// last: by the time that fails, its panel is gone.

import { useSyncExternalStore } from 'react';
import type { Ticker } from './symbols';

export type UnsavedDrawings = {
  symbol: Ticker;
  /** The whole document, as given to POST /api/drawings. */
  data: unknown;
  error: unknown;
};

let unsaved: readonly UnsavedDrawings[] = [];
const listeners = new Set<() => void>();

function update(next: readonly UnsavedDrawings[]): void {
  unsaved = next;
  for (const l of listeners) l();
}

export const unsavedDrawingsOf = (symbol: Ticker): UnsavedDrawings | undefined => unsaved.find((u) => u.symbol === symbol);

/** Every save writes all drawings of its symbol, so only the last one counts. */
export function drawingsNotSaved(drawings: UnsavedDrawings): void {
  update([...unsaved.filter((u) => u.symbol !== drawings.symbol), drawings]);
}

export function drawingsSaved(symbol: Ticker): void {
  if (unsavedDrawingsOf(symbol)) update(unsaved.filter((u) => u.symbol !== symbol));
}

function subscribe(listener: () => void): () => void {
  listeners.add(listener);
  return () => listeners.delete(listener);
}

/** One entry per symbol. */
export function useUnsavedDrawings(): readonly UnsavedDrawings[] {
  return useSyncExternalStore(subscribe, () => unsaved);
}
