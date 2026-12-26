// SPDX-License-Identifier: GPL-2.0-only
export const overlaySizes: number[] = [2048, 4096, 8192];

export function capacityRequest(disk: string, current: number, next: number): string {
  if (!disk.endsWith('.erofs') || !overlaySizes.includes(current) ||
    !overlaySizes.includes(next) || current === next) return '';
  return disk + '|' + current.toString() + '|' + next.toString();
}

export interface CapacityPlan {
  target: number;
  resizeFrom: number;
}

// A preference inherited from an older build must never authorize a shrink.
// Bind an explicit, single-use request to the disk and its observed length.
export function capacityPlan(disk: string, current: number, request: string, legacyRoot: number): CapacityPlan {
  if (!disk.endsWith('.erofs')) return { target: legacyRoot, resizeFrom: 0 };
  // A new overlay uses the backend default. A nonstandard existing image
  // must not inherit a different disk's preference.
  if (!overlaySizes.includes(current)) return { target: 0, resizeFrom: 0 };
  if (request) {
    for (const next of overlaySizes) {
      if (request === capacityRequest(disk, current, next))
        return { target: next, resizeFrom: current };
    }
  }
  return { target: current, resizeFrom: 0 };
}
