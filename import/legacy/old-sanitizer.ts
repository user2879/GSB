// 旧弹窗使用的“净化”写法快照（故障证据）：
// 1) 直接把批注 HTML 赋给 innerHTML，<script>/onerror 等可被浏览器执行；
// 2) 再用一条过于激进的正则白名单清洗，把 <strong>/<ol>/<li>/<a> 连同正文整段清掉。
// 新内核见 src/core/（分词树 + 标签白名单 IR + DOM API 挂载），不再使用本文件。
export function renderLegacyCommentUnsafe(rawHtml: string): string {
  // @deprecated 严禁在新代码中使用：不可信内容进入 innerHTML
  const withHtml = rawHtml;
  // 错误的“清洗”：只保留极少量标签，且正则不处理变形/嵌套/属性表达式
  const stripped = withHtml
    .replace(/<(?!\/?(p|br)\b)[^>]*>/gi, '');
  return stripped;
}

export function mountLegacyUnsafe(container: HTMLElement, rawHtml: string): void {
  container.innerHTML = renderLegacyCommentUnsafe(rawHtml);
}
