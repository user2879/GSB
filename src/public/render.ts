import type { AnnotationEntry, BlockType } from '../core/types';

export interface RenderedAnnotation {
  card: HTMLElement;
  descriptionElement: HTMLElement;
  sourceList: HTMLOListElement | null;
  blockCount: number;
  blockTypes: BlockType[];
}

function renderDescriptionBlocks(entry: AnnotationEntry, container: HTMLElement): { blockCount: number; blockTypes: BlockType[] } {
  const blocks = entry.description === '' ? [] : entry.description.split('\n\n');
  const types = entry.blockTypes ?? [];
  const actualTypes: BlockType[] = [];
  for (const [index, text] of blocks.entries()) {
    const type = types[index] === 'blockquote' ? 'blockquote' : 'paragraph';
    actualTypes.push(type);
    if (type === 'blockquote') {
      const quote = document.createElement('blockquote');
      quote.dataset.blockType = 'blockquote';
      const paragraph = document.createElement('p');
      paragraph.textContent = text;
      quote.append(paragraph);
      container.append(quote);
    } else {
      const paragraph = document.createElement('p');
      paragraph.dataset.blockType = 'paragraph';
      paragraph.textContent = text;
      container.append(paragraph);
    }
  }
  return { blockCount: blocks.length, blockTypes: actualTypes };
}

export function renderAnnotationCard(entry: AnnotationEntry): RenderedAnnotation {
  const card = document.createElement('article');
  card.className = 'public-card';
  card.dataset.annotationId = entry.annotationId;
  card.dataset.sourceStatus = entry.sourceStatus;

  const header = document.createElement('header');
  header.className = 'public-card-header';
  const identity = document.createElement('div');
  const id = document.createElement('h2');
  id.textContent = entry.sourceId;
  const location = document.createElement('p');
  location.className = 'public-location';
  location.textContent = entry.location;
  identity.append(id, location);

  const type = document.createElement('span');
  type.className = 'lesion-chip';
  type.dataset.lesionType = entry.lesionType;
  type.textContent = entry.lesionType;
  header.append(identity, type);

  const description = document.createElement('div');
  description.className = 'public-description';
  description.dataset.field = 'description';
  description.dataset.empty = String(entry.description === '');
  const structure = renderDescriptionBlocks(entry, description);

  const sourceSection = document.createElement('section');
  sourceSection.className = 'public-sources';
  const sourceHeading = document.createElement('h3');
  sourceHeading.textContent = `影像来源条目 · ${entry.sources.length}`;
  sourceSection.append(sourceHeading);

  let sourceList: HTMLOListElement | null = null;
  if (entry.sources.length > 0) {
    sourceList = document.createElement('ol');
    sourceList.className = 'public-source-list';
    for (const source of entry.sources) {
      const item = document.createElement('li');
      item.dataset.sourceUrl = source.url;
      const label = document.createElement('span');
      label.className = 'public-source-label';
      label.textContent = source.label;
      const url = document.createElement('span');
      url.className = 'public-source-url';
      url.textContent = source.url;
      item.append(label, url);
      sourceList.append(item);
    }
    sourceSection.append(sourceList);
  }

  const footer = document.createElement('footer');
  footer.className = 'public-card-footer';
  const signature = document.createElement('span');
  signature.dataset.field = 'reviewerSignature';
  signature.textContent = entry.reviewerSignature;
  const archiveMark = document.createElement('span');
  archiveMark.textContent = '修复组公开注记';
  footer.append(signature, archiveMark);

  card.append(header, description, sourceSection, footer);
  return {
    card,
    descriptionElement: description,
    sourceList,
    blockCount: structure.blockCount,
    blockTypes: structure.blockTypes,
  };
}
