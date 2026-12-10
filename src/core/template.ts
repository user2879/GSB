import { escapeAttribute, escapeText, escapeUnquotedAttribute } from './escape.js';

type PlaceholderValues = Readonly<Record<string, unknown>>;

const PLACEHOLDER = /\{\{\s*([A-Za-z0-9_.:-]{1,96})\s*\}\}/g;
const FORBIDDEN_KEYS = new Set(['__proto__', 'constructor', 'prototype']);

type ScanState =
  | 'text'
  | 'comment'
  | 'declaration'
  | 'tag-name'
  | 'before-attr'
  | 'attr-name'
  | 'after-attr'
  | 'before-value'
  | 'value-double'
  | 'value-single'
  | 'value-unquoted';

function buildLookup(values: PlaceholderValues): Map<string, unknown> {
  const lookup = new Map<string, unknown>();
  for (const [key, value] of Object.entries(values)) {
    if (FORBIDDEN_KEYS.has(key.toLowerCase())) continue;
    if (!lookup.has(key)) lookup.set(key, value);
    const lower = key.toLowerCase();
    if (!lookup.has(lower)) lookup.set(lower, value);
  }
  return lookup;
}

function lookupValue(lookup: ReadonlyMap<string, unknown>, key: string): { found: boolean; value?: unknown } {
  if (lookup.has(key)) return { found: true, value: lookup.get(key) };
  const lower = key.toLowerCase();
  if (lookup.has(lower)) return { found: true, value: lookup.get(lower) };
  return { found: false };
}

function rawValueToString(value: unknown): string {
  if (value === null || value === undefined) return '';
  if (typeof value === 'string') return value;
  if (typeof value === 'number' || typeof value === 'boolean' || typeof value === 'bigint') {
    return String(value);
  }
  if (Array.isArray(value)) return value.map((item) => rawValueToString(item)).join('');
  return '';
}

function resolveNestedRawValue(
  raw: string,
  lookup: ReadonlyMap<string, unknown>,
  stack: ReadonlySet<string>,
  depth: number,
  maxDepth: number,
): string {
  if (depth >= maxDepth || !raw.includes('{{')) return raw;
  let replaced = false;
  const next = raw.replace(PLACEHOLDER, (token, key: string) => {
    const lower = key.toLowerCase();
    if (stack.has(lower)) return token;
    const found = lookupValue(lookup, key);
    if (!found.found) return token;
    replaced = true;
    const nestedStack = new Set(stack);
    nestedStack.add(lower);
    return resolveNestedRawValue(
      rawValueToString(found.value),
      lookup,
      nestedStack,
      depth + 1,
      maxDepth,
    );
  });
  return replaced ? next : raw;
}

function replacementFor(
  key: string,
  lookup: ReadonlyMap<string, unknown>,
  maxDepth: number,
): string | null {
  const found = lookupValue(lookup, key);
  if (!found.found) return null;
  return resolveNestedRawValue(
    rawValueToString(found.value),
    lookup,
    new Set([key.toLowerCase()]),
    0,
    maxDepth,
  );
}

/**
 * Context-aware template expansion.
 *
 * Placeholder values are escaped for the exact context in which the token
 * appears. A value can never create an element, an attribute, or an event
 * handler, even when it is itself another placeholder or contains quotes and
 * angle brackets. Placeholder tokens in tag/attribute-name context are left
 * untouched and therefore parsed as harmless literal characters.
 */
export function interpolateTemplate(
  template: string,
  values: PlaceholderValues,
  maxDepth = 12,
): string {
  const lookup = buildLookup(values);
  let output = '';
  let state: ScanState = 'text';
  let quote: '"' | "'" | null = null;
  let index = 0;

  const appendPlaceholder = (rawToken: string, key: string): void => {
    if (state === 'text') {
      const replacement = replacementFor(key, lookup, maxDepth);
      output += replacement === null ? rawToken : escapeText(replacement);
      return;
    }
    if (state === 'value-double' || state === 'value-single') {
      const replacement = replacementFor(key, lookup, maxDepth);
      output += replacement === null ? rawToken : escapeAttribute(replacement);
      return;
    }
    if (state === 'value-unquoted') {
      const replacement = replacementFor(key, lookup, maxDepth);
      output += replacement === null ? rawToken : escapeUnquotedAttribute(replacement);
      return;
    }
    if (state === 'before-value') {
      const replacement = replacementFor(key, lookup, maxDepth);
      output += replacement === null ? rawToken : escapeUnquotedAttribute(replacement);
      state = 'value-unquoted';
      return;
    }
    output += rawToken;
  };

  while (index < template.length) {
    const character = template[index] ?? '';

    if (character === '{' && template.startsWith('{{', index)) {
      PLACEHOLDER.lastIndex = index;
      const match = PLACEHOLDER.exec(template);
      if (match && match.index === index && match[1]) {
        appendPlaceholder(match[0], match[1]);
        index += match[0].length;
        continue;
      }
    }

    if (state === 'text') {
      if (template.startsWith('<!--', index)) {
        state = 'comment';
        output += '<!--';
        index += 4;
        continue;
      }
      if (template.startsWith('<!', index) || template.startsWith('<?', index)) {
        state = 'declaration';
        output += character;
        index += 1;
        continue;
      }
      if (character === '<') {
        state = 'tag-name';
        output += character;
        index += 1;
        continue;
      }
      output += character;
      index += 1;
      continue;
    }

    if (state === 'comment') {
      if (template.startsWith('-->', index)) {
        output += '-->';
        index += 3;
        state = 'text';
      } else {
        output += character;
        index += 1;
      }
      continue;
    }

    if (state === 'declaration') {
      output += character;
      index += 1;
      if (character === '>') state = 'text';
      continue;
    }

    if (state === 'tag-name') {
      output += character;
      index += 1;
      if (character === '>') {
        state = 'text';
      } else if (character === '/' && template[index] === '>') {
        output += '>';
        index += 1;
        state = 'text';
      } else if (/\s/.test(character)) {
        state = 'before-attr';
      }
      continue;
    }

    if (state === 'before-attr') {
      output += character;
      index += 1;
      if (character === '>') state = 'text';
      else if (character === '"' || character === "'") {
        quote = character;
        state = character === '"' ? 'value-double' : 'value-single';
      } else if (!/\s/.test(character) && character !== '/') {
        state = 'attr-name';
      }
      continue;
    }

    if (state === 'attr-name') {
      output += character;
      index += 1;
      if (character === '>') {
        state = 'text';
      } else if (character === '=') {
        state = 'before-value';
      } else if (/\s/.test(character)) {
        state = 'after-attr';
      }
      continue;
    }

    if (state === 'after-attr') {
      output += character;
      index += 1;
      if (character === '>') state = 'text';
      else if (character === '=') state = 'before-value';
      else if (character === '"' || character === "'") {
        quote = character;
        state = character === '"' ? 'value-double' : 'value-single';
      } else if (!/\s/.test(character)) state = 'attr-name';
      continue;
    }

    if (state === 'before-value') {
      output += character;
      index += 1;
      if (character === '>') {
        state = 'text';
      } else if (!/\s/.test(character)) {
        if (character === '"' || character === "'") {
          quote = character;
          state = character === '"' ? 'value-double' : 'value-single';
        } else {
          state = 'value-unquoted';
        }
      }
      continue;
    }

    if (state === 'value-double' || state === 'value-single') {
      output += character;
      index += 1;
      if (character === quote) {
        quote = null;
        state = 'tag-name';
      }
      continue;
    }

    output += character;
    index += 1;
    if (/\s/.test(character)) {
      state = 'before-attr';
    } else if (character === '>') {
      state = 'text';
    }
  }

  return output;
}
