// Same-origin /api/* proxy: browser -> Pages Function -> Access(service token) -> tqtr server.
// Rationale and contract: docs/DESIGN.md section 2.

interface Env {
  TQTR_API_ORIGIN: string;
  CF_ACCESS_CLIENT_ID: string;
  CF_ACCESS_CLIENT_SECRET: string;
}

const FORWARDED_REQUEST_HEADERS = ['content-type', 'accept', 'last-event-id', 'origin', 'sec-fetch-site'];
const DROPPED_RESPONSE_HEADERS = ['set-cookie', 'content-length', 'content-encoding', 'transfer-encoding', 'connection'];

function readCookie(header: string | null, name: string): string | null {
  if (!header) return null;
  for (const part of header.split(';')) {
    const eq = part.indexOf('=');
    if (eq < 0) continue;
    if (part.slice(0, eq).trim() === name) return part.slice(eq + 1).trim();
  }
  return null;
}

function isJson(contentType: string | null): boolean {
  return (contentType ?? '').split(';')[0].trim().toLowerCase() === 'application/json';
}

// CSRF guard for state-changing requests. The Access cookie is SameSite=None by default, so a cross-site form or
// a page on a sibling subdomain could otherwise ride the user's session. Only same-origin JSON requests pass;
// cross-origin JSON would need a CORS preflight, which this proxy never answers.
function csrfRejection(request: Request): Response | null {
  if (request.method === 'GET' || request.method === 'HEAD') return null;
  if (request.method === 'OPTIONS') return jsonError(405, 'method-not-allowed', '허용되지 않은 요청입니다.');
  const origin = request.headers.get('origin');
  const sameOrigin =
    origin !== null ? origin === new URL(request.url).origin : request.headers.get('sec-fetch-site') === 'same-origin';
  if (!sameOrigin) return jsonError(403, 'csrf-rejected', '다른 사이트에서 온 요청은 처리하지 않습니다.');
  if (!isJson(request.headers.get('content-type'))) {
    return jsonError(415, 'unsupported-content-type', '요청은 application/json이어야 합니다.');
  }
  return null;
}

function jsonError(status: number, code: string, message: string): Response {
  return new Response(JSON.stringify({ error: { code, message } }), {
    status,
    headers: { 'content-type': 'application/json; charset=utf-8', 'cache-control': 'no-store' },
  });
}

export const onRequest: PagesFunction<Env> = async ({ request, env }) => {
  if (!env.TQTR_API_ORIGIN || !env.CF_ACCESS_CLIENT_ID || !env.CF_ACCESS_CLIENT_SECRET) {
    return jsonError(500, 'proxy-misconfigured', 'API 프록시 환경 변수가 설정되지 않았습니다.');
  }

  const rejected = csrfRejection(request);
  if (rejected) return rejected;

  const userAssertion =
    request.headers.get('cf-access-jwt-assertion') ?? readCookie(request.headers.get('cookie'), 'CF_Authorization');
  if (!userAssertion) {
    return jsonError(401, 'unauthorized', 'Cloudflare Access 로그인이 필요합니다. 페이지를 새로고침해 주세요.');
  }

  const incoming = new URL(request.url);
  const target = new URL(incoming.pathname + incoming.search, env.TQTR_API_ORIGIN);

  const headers = new Headers();
  for (const name of FORWARDED_REQUEST_HEADERS) {
    const value = request.headers.get(name);
    if (value !== null) headers.set(name, value);
  }
  headers.set('cf-access-client-id', env.CF_ACCESS_CLIENT_ID);
  headers.set('cf-access-client-secret', env.CF_ACCESS_CLIENT_SECRET);
  headers.set('x-tqtr-user-assertion', userAssertion);

  const hasBody = request.method !== 'GET' && request.method !== 'HEAD';
  let upstream: Response;
  try {
    upstream = await fetch(target.toString(), {
      method: request.method,
      headers,
      body: hasBody ? request.body : undefined,
      redirect: 'manual',
    });
  } catch {
    return jsonError(502, 'upstream-unavailable', 'API 서버에 연결할 수 없습니다.');
  }

  // Access answers a rejected service token with a login redirect; never hand that to the SPA.
  if (upstream.status >= 300 && upstream.status < 400) {
    return jsonError(502, 'upstream-auth-failed', 'API 서버 인증(Access 서비스 토큰)에 실패했습니다.');
  }

  const responseHeaders = new Headers(upstream.headers);
  for (const name of DROPPED_RESPONSE_HEADERS) responseHeaders.delete(name);
  responseHeaders.set('cache-control', 'no-store');
  return new Response(upstream.body, { status: upstream.status, headers: responseHeaders });
};
