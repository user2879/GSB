import { validateRegistryTarget, validateSourceValues } from './host-policy';
import { actualFormDataEntries, countOwnershipMismatches } from './form-ownership';
import type { CaptureResult, FormEntry, HostPolicy, SubmissionSnapshot } from './types';

export function captureSubmission(form: HTMLFormElement, baseHref: string, policy: HostPolicy): CaptureResult {
  const rawTarget = form.getAttribute('action') || baseHref;
  const targetCheck = validateRegistryTarget(rawTarget, baseHref, policy);
  const ownership = countOwnershipMismatches(form);
  const fields = actualFormDataEntries(form);
  const annotationId = fields.find((entry) => entry.name === 'annotationId')?.value ?? '';
  const sourceValues = fields.filter((entry) => entry.name === 'sourceUrl').map((entry) => entry.value);
  const sourceErrors = validateSourceValues(sourceValues, policy);

  const snapshot: SubmissionSnapshot | null =
    targetCheck.ok && annotationId
      ? {
          annotationId,
          fields,
          target: targetCheck.url?.href ?? '',
          idempotencyKey: `mural-annotation:${annotationId}`,
        }
      : null;

  return {
    snapshot,
    fields,
    target: targetCheck.url?.href ?? rawTarget,
    targetAllowed: targetCheck.ok,
    targetError: targetCheck.reason,
    sourceErrors,
    mismatchCount: ownership.mismatchCount,
    fieldCount: fields.length,
  };
}

export function fieldsToFormData(fields: FormEntry[]): FormData {
  const formData = new FormData();
  for (const entry of fields) formData.append(entry.name, entry.value);
  return formData;
}

export async function postSnapshot(snapshot: SubmissionSnapshot, signal?: AbortSignal): Promise<Response> {
  const body = new URLSearchParams();
  for (const entry of snapshot.fields) body.append(entry.name, entry.value);
  const response = await fetch(snapshot.target, {
    method: 'POST',
    body: body.toString(),
    headers: {
      'Content-Type': 'application/x-www-form-urlencoded;charset=UTF-8',
      'Idempotency-Key': snapshot.idempotencyKey,
    },
    credentials: 'same-origin',
    cache: 'no-store',
    signal,
  });
  if (!response.ok) throw new Error(`登记入口返回 ${response.status}`);
  return response;
}
