import { createHash } from 'node:crypto';

export function createRegistryState() {
  return {
    receipts: new Map(),
    order: [],
  };
}

function sendJson(response, statusCode, payload) {
  const body = JSON.stringify(payload);
  response.statusCode = statusCode;
  response.setHeader('Content-Type', 'application/json; charset=utf-8');
  response.setHeader('Content-Length', Buffer.byteLength(body));
  response.setHeader('Cache-Control', 'no-store');
  response.end(body);
}

async function readBody(request) {
  const chunks = [];
  for await (const chunk of request) chunks.push(Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk));
  return Buffer.concat(chunks);
}

function fieldsToObject(formData) {
  const fields = Object.create(null);
  for (const [name, value] of formData.entries()) {
    const text = typeof value === 'string' ? value : value.name;
    if (fields[name] === undefined) fields[name] = text;
    else if (Array.isArray(fields[name])) fields[name].push(text);
    else fields[name] = [fields[name], text];
  }
  return fields;
}

function searchParamsToObject(searchParams) {
  const fields = Object.create(null);
  for (const [name, value] of searchParams.entries()) {
    if (fields[name] === undefined) fields[name] = value;
    else if (Array.isArray(fields[name])) fields[name].push(value);
    else fields[name] = [fields[name], value];
  }
  return fields;
}

function isAllowedSource(raw) {
  if (typeof raw !== 'string' || !/^https?:\/\//.test(raw)) return false;
  try {
    const url = new URL(raw);
    return url.protocol === 'https:' && url.hostname === 'assets.mural-archive.example' && !url.username && !url.password;
  } catch {
    return false;
  }
}

async function handlePost(request, response, state) {
  const key = typeof request.headers['idempotency-key'] === 'string' ? request.headers['idempotency-key'] : '';
  if (!key) {
    sendJson(response, 400, { ok: false, error: '缺少 Idempotency-Key。' });
    return;
  }

  const body = await readBody(request);
  const contentType = request.headers['content-type'] ?? 'application/octet-stream';
  let fields;
  if (String(contentType).toLowerCase().includes('application/x-www-form-urlencoded')) {
    fields = searchParamsToObject(new URLSearchParams(body.toString('utf8')));
  } else {
    try {
      const parsed = new Request('http://registry.local/api/registry', {
        method: 'POST',
        headers: { 'content-type': contentType },
        body,
      });
      fields = fieldsToObject(await parsed.formData());
    } catch {
      sendJson(response, 400, { ok: false, error: '提交载荷不是可解析的表单数据。' });
      return;
    }
  }

  const existing = state.receipts.get(key);
  if (existing) {
    sendJson(response, 200, { ok: true, duplicate: true, annotationId: existing.annotationId, key });
    return;
  }

  const annotationId = typeof fields.annotationId === 'string' ? fields.annotationId : '';
  const sources = fields.sourceUrl === undefined ? [] : Array.isArray(fields.sourceUrl) ? fields.sourceUrl : [fields.sourceUrl];
  if (!annotationId) {
    sendJson(response, 422, { ok: false, error: '缺少注记编号。' });
    return;
  }
  if (sources.length === 0 || sources.some((source) => !isAllowedSource(source))) {
    sendJson(response, 422, { ok: false, error: '来源地址不被接受。' });
    return;
  }

  const receipt = {
    key,
    annotationId,
    fields,
    receivedAt: new Date().toISOString(),
    digest: createHash('sha256').update(key).digest('hex').slice(0, 12),
  };
  state.receipts.set(key, receipt);
  state.order.push(key);
  sendJson(response, 201, { ok: true, duplicate: false, annotationId, key });
}

function handleGet(response, state) {
  const receipts = state.order.map((key) => state.receipts.get(key)).filter(Boolean);
  sendJson(response, 200, { count: receipts.length, receipts });
}

export async function handleRegistryRequest(request, response, state) {
  const url = new URL(request.url ?? '/', 'http://registry.local');
  if (url.pathname === '/api/registry/health') {
    sendJson(response, 200, { ok: true, inFlightLimit: 8 });
    return true;
  }
  if (url.pathname === '/api/registry/receipts' && (request.method === 'GET' || request.method === 'HEAD')) {
    handleGet(response, state);
    return true;
  }
  if (url.pathname === '/api/registry' && request.method === 'HEAD') {
    response.statusCode = 204;
    response.end();
    return true;
  }
  if (url.pathname === '/api/registry' && request.method === 'POST') {
    await handlePost(request, response, state);
    return true;
  }
  if (url.pathname.startsWith('/api/registry')) {
    sendJson(response, 405, { ok: false, error: '只接受注记登记表单与回执查询。' });
    return true;
  }
  return false;
}
