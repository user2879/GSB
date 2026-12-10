// @vitest-environment jsdom
import { beforeEach, describe, expect, it } from 'vitest';
import policyData from '../src/generated/policy.json';
import { captureSubmission } from '../src/core/submission';
import { actualFormDataEntries, countOwnershipMismatches, ownedControlEntries } from '../src/core/form-ownership';
import type { HostPolicy } from '../src/core/types';

const policy = policyData as HostPolicy;
const base = 'http://127.0.0.1:4173/';

function mountForm(): HTMLFormElement {
  document.body.innerHTML = `
    <form id="annotation-form" action="/api/registry" method="post">
      <input type="hidden" name="annotationId" value="GSB-TEST-0001" />
      <select name="lesionType"><option value="空鼓" selected>空鼓</option></select>
      <input type="text" name="location" value="第 01 窟 / 北壁 / 第 001 处" readonly />
      <textarea name="description"></textarea>
      <input type="text" name="sourceUrl" value="https://assets.mural-archive.example/a.jpg" />
      <input type="text" name="sourceUrl" value="https://assets.mural-archive.example/a.jpg" />
      <input type="text" name="sourceLabel" value="来源甲" />
      <input type="text" name="sourceLabel" value="来源乙" />
      <input type="hidden" name="auxiliaryChecklist" value="不应进入注记表单" form="source-aux-form" />
    </form>
    <aside>
      <input id="signature" type="text" name="reviewerSignature" value="复核人：测试" form="annotation-form" />
    </aside>
    <form id="source-aux-form"><input type="hidden" name="auxiliaryField" value="仅辅助表单" /></form>
  `;
  return document.querySelector<HTMLFormElement>('#annotation-form')!;
}

describe('表单控件归属与提交快照', () => {
  beforeEach(() => mountForm());

  it('按 form 作用范围与 form 属性共同归属控件', () => {
    const form = document.querySelector<HTMLFormElement>('#annotation-form')!;
    form.querySelector<HTMLTextAreaElement>('textarea')!.value = '';
    const expected = ownedControlEntries(form);
    const actual = actualFormDataEntries(form);
    expect(actual).toEqual(expected);
    expect(countOwnershipMismatches(form).mismatchCount).toBe(0);
    expect(actual.filter((entry) => entry.name === 'sourceUrl')).toHaveLength(2);
    expect(actual.find((entry) => entry.name === 'description')?.value).toBe('');
    expect(actual.some((entry) => entry.name === 'reviewerSignature')).toBe(true);
    expect(actual.some((entry) => entry.name === 'auxiliaryChecklist')).toBe(false);
    expect(actual.some((entry) => entry.name === 'auxiliaryField')).toBe(false);
  });

  it('抓取当前输入值而不是旧值，并保留空文本与重复控件', () => {
    const form = document.querySelector<HTMLFormElement>('#annotation-form')!;
    form.querySelector<HTMLTextAreaElement>('textarea')!.value = '';
    form.querySelector<HTMLInputElement>('input[name="sourceUrl"]')!.value = 'https://assets.mural-archive.example/new.jpg';
    document.querySelector<HTMLInputElement>('#signature')!.value = '复核人：新签名';
    const result = captureSubmission(form, base, policy);
    expect(result.mismatchCount).toBe(0);
    expect(result.sourceErrors).toEqual([]);
    expect(result.snapshot?.fields).toContainEqual({ name: 'description', value: '' });
    expect(result.snapshot?.fields.filter((entry) => entry.name === 'sourceUrl')).toEqual([
      { name: 'sourceUrl', value: 'https://assets.mural-archive.example/new.jpg' },
      { name: 'sourceUrl', value: 'https://assets.mural-archive.example/a.jpg' },
    ]);
    expect(result.snapshot?.fields).toContainEqual({ name: 'reviewerSignature', value: '复核人：新签名' });
  });

  it('相对路径与异常协议不会生成已放行提交', () => {
    const form = document.querySelector<HTMLFormElement>('#annotation-form')!;
    form.querySelector<HTMLInputElement>('input[name="sourceUrl"]')!.value = 'media/plates/a.jpg';
    const result = captureSubmission(form, base, policy);
    expect(result.sourceErrors).toHaveLength(1);
    expect(result.targetAllowed).toBe(true);
  });
});
