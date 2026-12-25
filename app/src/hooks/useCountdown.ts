import { useEffect, useRef, useState } from 'react';
import type { Automation } from '../protocol/messages';

/**
 * A timer automation arrives with `left_s` as of the snapshot. This returns a function
 * giving the seconds left *now*, re-rendering once a second while any timer is pending.
 */
export function useCountdown(automations: Automation[]): (a: Automation) => number {
  const receivedAt = useRef(Date.now());
  const [, tick] = useState(0);
  const waiting = automations.filter((a) => a.kind === 'timer');

  useEffect(() => {
    receivedAt.current = Date.now();
    tick((n) => n + 1);
  }, [automations]);

  useEffect(() => {
    if (waiting.length === 0) return;
    const h = setInterval(() => tick((n) => n + 1), 1000);
    return () => clearInterval(h);
  }, [waiting.length]);

  return (a: Automation) => {
    const gone = Math.floor((Date.now() - receivedAt.current) / 1000);
    return Math.max(0, (a.left_s ?? 0) - gone);
  };
}
