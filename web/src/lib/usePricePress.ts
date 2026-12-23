import { useRef, type KeyboardEvent, type MouseEvent, type PointerEvent } from 'react';

export type PickPrice = (price: number) => void;

/**
 * Handlers for something that shows a live price and picks it when pressed. A click arrives only when the press ends,
 * so the price on screen when the press began is the one picked, whatever the element shows by then.
 */
export function usePricePress(onPick: PickPrice) {
  const press = useRef<{ price: number | null; byKey: boolean } | null>(null);
  return (price: number | null) => ({
    onPointerDown: (e: PointerEvent) => {
      // While another button is down, the main one comes without its own pointerdown; that click picks the price it finds.
      press.current = e.button === 0 ? { price, byKey: false } : null;
    },
    onBlur: () => {
      // Moving on with Space still down abandons the press; a later scripted click must not pick its price.
      if (press.current?.byKey) press.current = null;
    },
    onKeyDown: (e: KeyboardEvent) => {
      if (e.key !== 'Enter' && e.key !== ' ') return;
      if (!e.repeat) press.current = { price, byKey: true };
      else if (e.key === 'Enter') e.preventDefault(); // it would click again on every repeat, with a newer price each time
    },
    onClick: (e: MouseEvent) => {
      const began = press.current;
      press.current = null;
      // `detail` is 0 for clicks without a pointer. A press of the other kind was abandoned, so it says nothing here.
      const picked = began !== null && began.byKey === (e.detail === 0) ? began.price : price;
      if (picked !== null) onPick(picked);
    },
  });
}
