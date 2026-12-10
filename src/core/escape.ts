const TEXT_ESCAPES: Readonly<Record<string, string>> = {
  '&': '&amp;',
  '<': '&lt;',
  '>': '&gt;',
};

const ATTR_ESCAPES: Readonly<Record<string, string>> = {
  '&': '&amp;',
  '<': '&lt;',
  '>': '&gt;',
  '"': '&quot;',
  "'": '&#39;',
};

const UNQUOTED_ATTR_ESCAPES: Readonly<Record<string, string>> = {
  ...ATTR_ESCAPES,
  ' ': '&#32;',
  '\t': '&#9;',
  '\n': '&#10;',
  '\r': '&#13;',
  '\f': '&#12;',
  '=': '&#61;',
  '`': '&#96;',
};

function escapeWith(value: string, table: Readonly<Record<string, string>>): string {
  return value.replace(/[&<>"'\s=`]/g, (character) => table[character] ?? character);
}

export function escapeText(value: string): string {
  return value.replace(/[&<>]/g, (character) => TEXT_ESCAPES[character] ?? character);
}

export function escapeAttribute(value: string): string {
  return escapeWith(value, ATTR_ESCAPES);
}

export function escapeUnquotedAttribute(value: string): string {
  return escapeWith(value, UNQUOTED_ATTR_ESCAPES);
}
