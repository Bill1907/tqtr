import { useSyncExternalStore } from 'react';
import { API_BASE } from '../config';

export class ApiError extends Error {
  readonly status: number;
  readonly code: string;

  constructor(status: number, code: string, message: string) {
    super(message);
    this.name = 'ApiError';
    this.status = status;
    this.code = code;
  }
}

export const SESSION_EXPIRED_MESSAGE = 'Cloudflare Access 세션이 만료되었습니다. 페이지를 새로고침해 다시 로그인해 주세요.';

// --- Access session-expired flag (drives the global banner) ---

let sessionExpired = false;
const sessionListeners = new Set<() => void>();

export function markSessionExpired(): void {
  if (sessionExpired) return;
  sessionExpired = true;
  for (const l of sessionListeners) l();
}

function subscribeSession(listener: () => void): () => void {
  sessionListeners.add(listener);
  return () => sessionListeners.delete(listener);
}

export function useSessionExpired(): boolean {
  return useSyncExternalStore(subscribeSession, () => sessionExpired);
}

// --- request ---

export function apiUrl(path: string): string {
  return `${API_BASE}${path}`;
}

type ErrorBody = { error: { code: string | null; message: string | null } };

/** Narrows the server error envelope `{error:{code,message}}`; non-string fields become null. */
function parseErrorBody(v: unknown): ErrorBody | null {
  if (typeof v !== 'object' || v === null || !('error' in v)) return null;
  const e = v.error;
  if (typeof e !== 'object' || e === null) return null;
  const code = 'code' in e && typeof e.code === 'string' ? e.code : null;
  const message = 'message' in e && typeof e.message === 'string' ? e.message : null;
  return { error: { code, message } };
}

export async function request<T>(method: 'GET' | 'POST' | 'DELETE', path: string, body?: unknown): Promise<T> {
  const headers: Record<string, string> = { accept: 'application/json' };
  // The server and the /api proxy reject state-changing requests that are not application/json (CSRF guard:
  // cross-site forms can only send text/plain, urlencoded or multipart without a preflight).
  if (method !== 'GET') headers['content-type'] = 'application/json';

  let res: Response;
  try {
    res = await fetch(apiUrl(path), {
      method,
      headers,
      credentials: 'same-origin',
      // The API never redirects; a redirect means Access wants a fresh login for this host.
      redirect: 'manual',
      body: body === undefined ? undefined : JSON.stringify(body),
    });
  } catch {
    throw new ApiError(0, 'network-error', '서버에 연결할 수 없습니다. 네트워크 상태를 확인해 주세요.');
  }

  if (res.type === 'opaqueredirect' || res.status === 401) {
    markSessionExpired();
    let message = SESSION_EXPIRED_MESSAGE;
    if (res.status === 401) {
      const body = parseErrorBody(await res.json().catch(() => null));
      if (body?.error.message) message = body.error.message;
    }
    throw new ApiError(401, 'unauthorized', message);
  }

  const text = await res.text();
  let parsed: unknown = null;
  if (text) {
    try {
      parsed = JSON.parse(text);
    } catch {
      parsed = null;
    }
  }

  if (!res.ok) {
    const body = parseErrorBody(parsed);
    if (body) {
      throw new ApiError(
        res.status,
        body.error.code ?? 'error',
        body.error.message ?? `요청에 실패했습니다 (HTTP ${res.status}).`,
      );
    }
    throw new ApiError(res.status, 'http-error', `요청에 실패했습니다 (HTTP ${res.status}).`);
  }
  if (text && parsed === null) throw new ApiError(res.status, 'invalid-response', '서버 응답을 해석할 수 없습니다.');
  return parsed as T;
}

export function errorMessage(err: unknown): string {
  if (err instanceof ApiError) return err.message;
  if (err instanceof Error) return err.message;
  return String(err);
}
