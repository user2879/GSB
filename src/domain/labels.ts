export const SOURCE_REASON_LABELS: Record<string, string> = {
  'source-absent': '资料未提供来源链接',
  'registered-host': '登记机构主机范围内的合法 HTTPS 链接',
  'duplicate-declaration': '同一目标存在重复声明，拒绝导航',
  'host-not-registered': '主机不在合作机构登记清单',
  'protocol-relative-url': '协议相对地址（//host），拒绝导航',
  'case-mutated-declaration': '协议或主机大小写变形，拒绝导航',
  'character-entity-encoding': '字符实体变形写法，拒绝导航',
  'non-https-protocol': '非 HTTPS 协议，拒绝导航',
  'malformed-url': '链接格式异常，拒绝导航',
  'unsafe-whitespace-or-control-character': '含空白或控制字符，拒绝导航',
  'userinfo-not-allowed': '链接含用户信息，拒绝导航',
  'scheme-not-in-registry': '协议未在登记清单中授权'
};

export const PREVIEW_REASON_LABELS: Record<string, string> = {
  'preview-document-absent': '原始稿件没有内嵌预览文档',
  'public-safe-content': '已提取为公开安全结构块',
  'untrusted-markup-neutralized': '检出脚本/表单/事件等不可信片段，已在构建期移除',
  'internal-scope': '属于内部预览范围声明，公开路径不呈现',
  'internal-resource-reference': '引用了内部预览资源',
  'internal-preview-address': '包含内部预览条目地址',
  'no-public-safe-content': '未提取到可公开呈现的安全内容'
};

export function reasonLabel(code: string, dictionary: Record<string, string>): string {
  return dictionary[code] ?? code;
}

export const PERMISSION_LABELS: Array<{ key: string; label: string }> = [
  { key: 'scriptExecution', label: '脚本执行' },
  { key: 'formSubmission', label: '表单提交' },
  { key: 'parentDocumentWrite', label: '父页写入' },
  { key: 'topLevelNavigation', label: '顶层跳转' },
  { key: 'popupWindow', label: '弹窗窗口' },
  { key: 'iframeEmbedding', label: '嵌套框架' },
  { key: 'externalResourceRequest', label: '外部资源请求' }
];
