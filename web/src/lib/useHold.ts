import { useCallback, useEffect, useRef, useState } from 'react';

/** Longest time a list stands still, however long the user keeps aiming. */
const MAX_HOLD_MS = 3000;

/**
 * Freezes a fast-changing list while the user is aiming at one of its rows. `hold()` keeps the value on screen for at
 * most MAX_HOLD_MS, counted from the first call: calls during a hold do not extend it, and the first one after it holds
 * the newest value. `release()` ends it at once.
 */
export function useHold<T>(live: T) {
  const [held, setHeld] = useState<{ value: T } | null>(null);
  const timer = useRef(0);

  const release = useCallback(() => {
    window.clearTimeout(timer.current);
    timer.current = 0;
    setHeld(null);
  }, []);

  const hold = () => {
    if (timer.current !== 0) return;
    timer.current = window.setTimeout(release, MAX_HOLD_MS);
    setHeld({ value: live });
  };

  useEffect(() => release, [release]);

  return {
    value: held ? held.value : live,
    /** True once an update is being kept back. */
    behind: held !== null && held.value !== live,
    hold,
    release,
  };
}
