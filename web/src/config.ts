/** Prefix for every API request: `${API_BASE}/api/...`. Empty = same origin (DESIGN.md §2). */
export const API_BASE: string = (import.meta.env.VITE_API_BASE ?? '').trim().replace(/\/+$/, '');
