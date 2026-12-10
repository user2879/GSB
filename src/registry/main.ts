import '../styles.css';
import policyData from '../generated/policy.json';
import type { HostPolicy } from '../core/types';

const policy = policyData as HostPolicy;
const app = document.querySelector<HTMLDivElement>('#app');
if (!app) throw new Error('缺少页面挂载点。');

app.innerHTML = `
  <div class="public-shell registry-shell">
    <header class="topbar">
      <div class="brand-block">
        <p class="eyebrow">石窟壁画修复组 · 组内</p>
        <h1>来源登记入口</h1>
      </div>
      <nav class="topnav" aria-label="站点导航">
        <a href="/">注记编辑</a>
        <span class="nav-current" aria-current="page">来源登记入口</span>
        <a href="/published/">公开成果页</a>
      </nav>
    </header>

    <main class="registry-grid">
      <section class="registry-card">
        <p class="eyebrow">提交目标</p>
        <h2>来源登记表单端点</h2>
        <dl>
          <dt>实际地址</dt><dd><code id="registry-endpoint"></code></dd>
          <dt>允许主机</dt><dd id="registry-hosts"></dd>
          <dt>在途上限</dt><dd>8 条注记</dd>
          <dt>幂等键</dt><dd>同一注记重试复用首次提交键</dd>
        </dl>
        <p class="field-note">注记编辑页在每次提交时按表单归属抓取控件，并以该地址接收登记回执。</p>
      </section>

      <section class="registry-card">
        <p class="eyebrow">回执台账</p>
        <h2>本机登记入口已接收注记</h2>
        <p id="receipt-summary" class="field-note">正在读取回执…</p>
        <ol id="receipt-list" class="receipt-list"></ol>
      </section>
    </main>

    <footer class="public-footer">本页仅用于组内来源登记核对，不属于对外公开成果。</footer>
  </div>
`;

const endpoint = new URL(policy.registry.endpoint, location.href).href;
const endpointEl = document.querySelector<HTMLElement>('#registry-endpoint');
const hostsEl = document.querySelector<HTMLElement>('#registry-hosts');
const summaryEl = document.querySelector<HTMLElement>('#receipt-summary');
const listEl = document.querySelector<HTMLOListElement>('#receipt-list');
if (endpointEl) endpointEl.textContent = endpoint;
if (hostsEl) hostsEl.textContent = policy.registry.hosts.join(' · ');

interface Receipt {
  key: string;
  annotationId: string;
  receivedAt: string;
  fields: Record<string, string | string[]>;
}

async function refreshReceipts(): Promise<void> {
  if (!summaryEl || !listEl) return;
  try {
    const response = await fetch('/api/registry/receipts', { cache: 'no-store' });
    if (!response.ok) throw new Error(`HTTP ${response.status}`);
    const payload = (await response.json()) as { receipts: Receipt[]; count: number };
    summaryEl.textContent = `已接收 ${payload.count} 条已登记注记；同一幂等键只保留一条。`;
    const fragment = document.createDocumentFragment();
    for (const receipt of [...payload.receipts].reverse()) {
      const item = document.createElement('li');
      const id = document.createElement('strong');
      id.textContent = receipt.annotationId;
      const meta = document.createElement('span');
      const sourceCount = Array.isArray(receipt.fields.sourceUrl) ? receipt.fields.sourceUrl.length : receipt.fields.sourceUrl ? 1 : 0;
      meta.textContent = ` · ${sourceCount} 个来源 · ${new Date(receipt.receivedAt).toLocaleTimeString('zh-CN')}`;
      item.append(id, meta);
      fragment.append(item);
    }
    listEl.replaceChildren(fragment);
  } catch {
    summaryEl.textContent = '静态托管模式未启用登记回执接口；注记编辑页的提交仍会发往页面提示的同源登记入口。';
    listEl.replaceChildren();
  }
}

void refreshReceipts();
