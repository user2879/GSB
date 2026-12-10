import type { FormEntry } from './types';

type NamedControl = HTMLInputElement | HTMLSelectElement | HTMLTextAreaElement | HTMLButtonElement | HTMLOutputElement;

function controlName(control: Element): string {
  return 'name' in control && typeof (control as NamedControl).name === 'string' ? (control as NamedControl).name : '';
}

export function isSuccessfulControl(control: Element): control is NamedControl {
  const name = controlName(control);
  if (!name) return false;
  if (!(control instanceof HTMLInputElement || control instanceof HTMLSelectElement || control instanceof HTMLTextAreaElement || control instanceof HTMLButtonElement || control instanceof HTMLOutputElement)) {
    return false;
  }
  if (control instanceof HTMLButtonElement) return false;
  if (control instanceof HTMLOutputElement) return false;
  if (control.disabled) return false;
  if (control instanceof HTMLInputElement) {
    if (['submit', 'button', 'reset', 'image', 'file'].includes(control.type)) return false;
    if ((control.type === 'checkbox' || control.type === 'radio') && !control.checked) return false;
  }
  return true;
}

export function ownedControlEntries(form: HTMLFormElement): FormEntry[] {
  return Array.from(form.elements)
    .filter(isSuccessfulControl)
    .map((control) => ({ name: control.name, value: control.value }));
}

export function actualFormDataEntries(form: HTMLFormElement): FormEntry[] {
  return Array.from(new FormData(form).entries()).map(([name, value]) => ({
    name,
    value: typeof value === 'string' ? value : value.name,
  }));
}

export function countOwnershipMismatches(form: HTMLFormElement): { expected: FormEntry[]; actual: FormEntry[]; mismatchCount: number } {
  const expected = ownedControlEntries(form);
  const actual = actualFormDataEntries(form);
  let mismatchCount = Math.abs(expected.length - actual.length);
  const length = Math.min(expected.length, actual.length);
  for (let index = 0; index < length; index += 1) {
    const expectedEntry = expected[index];
    const actualEntry = actual[index];
    if (!expectedEntry || !actualEntry || expectedEntry.name !== actualEntry.name || expectedEntry.value !== actualEntry.value) {
      mismatchCount += 1;
    }
  }
  return { expected, actual, mismatchCount };
}
