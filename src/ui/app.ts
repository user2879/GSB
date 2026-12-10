import type { ApiClient } from '../core/api';
import { Store } from '../core/store';
import type { PageEntry, SyncState, TranscriptEntry, VolumeMeta } from '../core/types';
import { frame } from '../core/scheduler';
import { h, on } from './dom';
import { VirtualList } from './virtualList';

interface RowModel {
  key: string;
  kind: 'live' | 'removed';
  page?: PageEntry;
  ordinal: number;
  removedPageId?: string;
}

const SYNC_LABEL: Record<SyncState, string> = {
  synced: '已与当前修订核对',
  checking: '正在核对修订…',
  stale: '等待核对',
  offline: '接口不可用',
};

export class App {
  readonly element: HTMLElement;
  private readonly headerBadge: HTMLElement;
  private readonly revisionLabel: HTMLElement;
  private readonly pageLabel: HTMLElement;
  private readonly volumeSelect: HTMLSelectElement;
  private readonly imageWrap: HTMLElement;
  private readonly image: HTMLImageElement;
  private readonly transcriptPanel: HTMLElement;
  private readonly list: VirtualList<RowModel>;
  private addedSet = new Set<string>();
  private readonly disposers: Array<() => void> = [];
  private currentImageUrl: string | null = null;

  constructor(
    private readonly store: Store,
    private readonly api: ApiClient,
  ) {
    this.volumeSelect = h('select', {
      class: 'volume-select',
      'aria-label': '选择卷宗',
    }) as HTMLSelectElement;
    this.headerBadge = h('span', {
      class: 'sync-badge sync-checking',
      'data-testid': 'sync-badge',
      text: SYNC_LABEL.checking,
    });
    this.revisionLabel = h('span', { class: 'revision-label', 'data-testid': 'revision-label' });
    this.pageLabel = h('span', { class: 'page-label', 'data-testid': 'page-label' });

    const header = h('header', { class: 'app-header' }, [
      h('div', { class: 'header-row' }, [
        h('h1', { text: '手稿转写台' }),
        this.volumeSelect,
      ]),
      h('div', { class: 'header-row header-meta' }, [
        this.headerBadge,
        this.revisionLabel,
        this.pageLabel,
      ]),
    ]);

    this.image = h('img', {
      class: 'page-image',
      alt: '手稿影像页',
      'data-testid': 'page-image',
      decoding: 'async',
    }) as HTMLImageElement;
    this.imageWrap = h('div', { class: 'image-wrap', 'data-testid': 'image-wrap' }, [this.image]);

    this.transcriptPanel = h('section', {
      class: 'transcript-panel',
      'aria-label': '转写段落',
      'data-testid': 'transcript-panel',
    });

    this.list = new VirtualList<RowModel>({
      itemHeight: 44,
      overscan: 8,
      getKey: (row) => row.key,
      renderItem: (row) => this.renderRow(row),
    });
    this.list.element.classList.add('page-list');
    this.list.element.setAttribute('aria-label', '影像页清单');
    this.list.element.setAttribute('data-testid', 'page-list');

    this.element = h('div', { class: 'app-shell' }, [
      header,
      h('main', { class: 'workspace' }, [
        h('aside', { class: 'list-pane', 'data-testid': 'list-pane' }, [this.list.element]),
        h('section', { class: 'image-pane', 'data-testid': 'image-pane' }, [this.imageWrap]),
        this.transcriptPanel,
      ]),
    ]);

    this.disposers.push(
      on(this.volumeSelect, 'change', () => {
        this.store.setActiveVolume(this.volumeSelect.value);
        void this.activate();
      }),
      on(this.image, 'error', () => {
        this.imageWrap.classList.add('image-missing');
      }),
    );
    this.disposers.push(store.subscribe(() => this.render()));
  }

  private renderRow(row: RowModel): HTMLElement {
    if (row.kind === 'removed') {
      return h('button', {
        class: 'page-row page-row-removed',
        type: 'button',
        disabled: true,
        'data-testid': 'removed-page-row',
        'data-page-id': row.removedPageId,
      }, [
        h('span', { class: 'row-ordinal', text: `#${row.ordinal}` }),
        h('span', { class: 'row-mark', text: '已删除' }),
      ]);
    }
    const page = row.page!;
    const isNew = this.addedSet.has(page.pageId);
    const isCurrent = this.store.getView()?.currentPageId === page.pageId;
    const classes = ['page-row'];
    if (isNew) classes.push('page-row-new');
    if (isCurrent) classes.push('page-row-current');
    const button = h('button', {
      class: classes.join(' '),
      type: 'button',
      'data-testid': 'page-row',
      'data-page-id': page.pageId,
    }, [
      h('span', { class: 'row-ordinal', text: `#${page.ordinal}` }),
      h('span', { class: 'row-mark', text: isNew ? '新增' : '' }),
    ]) as HTMLButtonElement;
    on(button, 'click', () => this.store.selectPage(page.pageId));
    return button;
  }

  async start(metas: VolumeMeta[], initialVolumeId: string): Promise<void> {
    for (const meta of metas) {
      this.volumeSelect.append(
        h('option', { value: meta.volumeId, text: `${meta.title}（${meta.pageCount} 页）` }),
      );
    }
    this.volumeSelect.value = initialVolumeId;
    this.store.setActiveVolume(initialVolumeId);
    await this.activate();
  }

  private async activate(): Promise<void> {
    const volumeId = this.store.getActiveVolumeId();
    if (!volumeId) return;
    await this.store.loadInitial(volumeId);
  }

  async reconcile(): Promise<void> {
    const volumeId = this.store.getActiveVolumeId();
    if (!volumeId) return;
    await this.store.reconcile(volumeId);
  }

  private render(): void {
    const view = this.store.getView();
    if (!view) return;
    this.headerBadge.className = `sync-badge sync-${view.sync}`;
    this.headerBadge.textContent =
      view.sync === 'synced' && view.lastCheckedAt
        ? `${SYNC_LABEL.synced} · ${new Date(view.lastCheckedAt).toLocaleTimeString()}`
        : SYNC_LABEL[view.sync];

    const snapshot = view.snapshot;
    if (snapshot) {
      this.revisionLabel.textContent = `修订号 r${snapshot.revision}`;
      this.revisionLabel.setAttribute('data-revision', String(snapshot.revision));
    }
    const current = this.store.currentPage();
    this.pageLabel.textContent = current
      ? `当前页 #${current.ordinal}（${current.pageId}）`
      : '当前页 无';

    this.addedSet = new Set(view.addedPageIds);

    if (snapshot) this.renderRows(view.removedPageIds, snapshot.pages);
    this.renderImage(current);
    this.renderTranscripts(view.sync);
  }

  private renderRows(removedPageIds: string[], pages: readonly PageEntry[]): void {
    const rows: RowModel[] = pages.map((page) => ({
      key: page.pageId,
      kind: 'live',
      page,
      ordinal: page.ordinal,
    }));
    for (const removedId of removedPageIds) {
      rows.push({
        key: `removed:${removedId}`,
        kind: 'removed',
        ordinal: this.ordinalOf(removedId),
        removedPageId: removedId,
      });
    }
    rows.sort((a, b) => a.ordinal - b.ordinal);
    this.list.setItems(rows);
    const currentId = this.store.getView()?.currentPageId;
    if (currentId) this.list.scrollToKey(currentId);
  }

  private ordinalOf(pageId: string): number {
    const numeric = Number(pageId.replace(/\D/g, ''));
    return Number.isFinite(numeric) ? numeric : 0;
  }

  private renderImage(current: PageEntry | null): void {
    const volumeId = this.store.getActiveVolumeId();
    if (!current || !volumeId) {
      this.image.removeAttribute('src');
      this.currentImageUrl = null;
      return;
    }
    const url = this.api.imageUrl(volumeId, current.imageId);
    if (url === this.currentImageUrl) return;
    this.currentImageUrl = url;
    this.imageWrap.classList.remove('image-missing');
    this.image.setAttribute('data-page-id', current.pageId);
    this.image.src = url;
  }

  private renderTranscripts(sync: SyncState): void {
    const entries = this.store.transcriptsForCurrentPage();
    const locked = sync === 'checking';
    this.transcriptPanel.replaceChildren();
    this.transcriptPanel.append(
      h('h2', { class: 'panel-title', text: '转写对照' }),
      h('p', {
        class: locked ? 'lock-note lock-on' : 'lock-note',
        text: locked ? '修订核对中，暂时锁定录入' : '可以继续录入',
        'data-testid': 'lock-note',
      }),
    );
    if (entries.length === 0) {
      this.transcriptPanel.append(
        h('p', { class: 'empty-note', text: '本页暂无转写段落（允许空条目）' }),
      );
      return;
    }
    for (const entry of entries) this.transcriptPanel.append(this.entryNode(entry, locked));
  }

  private entryNode(entry: TranscriptEntry, locked: boolean): HTMLElement {
    const draft = this.store.getDraft(entry.entryId);
    const textarea = h('textarea', {
      class: 'transcript-input',
      rows: 4,
      disabled: locked,
      placeholder: entry.empty ? '（空条目：等待补录）' : '',
      'data-testid': 'transcript-input',
      'data-entry-id': entry.entryId,
      'data-page-id': entry.pageId,
    }) as HTMLTextAreaElement;
    textarea.value = draft?.text ?? entry.text;
    on(textarea, 'input', () => {
      this.store.updateDraft(entry.entryId, entry.pageId, textarea.value);
    });

    const submit = h('button', {
      class: 'transcript-submit',
      type: 'button',
      disabled: locked,
      text: draft?.dirty ? '提交（有未保存修改）' : '提交',
      'data-testid': 'transcript-submit',
    }) as HTMLButtonElement;
    on(submit, 'click', async () => {
      submit.disabled = true;
      try {
        await this.store.submitDraft(entry.entryId);
        await frame();
      } catch (error) {
        submit.textContent = error instanceof Error ? error.message : '提交失败';
        setTimeout(() => {
          submit.disabled = locked;
          submit.textContent = '提交';
        }, 1800);
      }
    });

    return h('article', { class: 'transcript-entry', 'data-entry-id': entry.entryId }, [
      h('div', { class: 'entry-head', text: `段落 ${entry.entryId}${entry.empty ? ' · 空条目' : ''}` }),
      textarea,
      submit,
    ]);
  }

  dispose(): void {
    for (const dispose of this.disposers) dispose();
    this.list.dispose();
  }
}
