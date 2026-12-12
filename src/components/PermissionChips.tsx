import type { PreviewPermissionMatrix } from '../domain/security';
import { PERMISSION_LABELS } from '../domain/labels';

interface PermissionChipsProps {
  permissions: PreviewPermissionMatrix;
  state: 'absent' | 'restricted' | 'allowed';
}

export function PermissionChips({ permissions, state }: PermissionChipsProps) {
  if (state === 'absent') {
    return (
      <div className="permission-chips" aria-label="预览权限结论">
        <span className="perm-chip">无预览文档</span>
        <span className="perm-chip">无可执行上下文</span>
      </div>
    );
  }

  return (
    <div className="permission-chips" aria-label="预览区实际权限结论">
      {PERMISSION_LABELS.map((item) => {
        const value = permissions[item.key as keyof PreviewPermissionMatrix];
        const denied = typeof value === 'string' && value.startsWith('denied');
        const label = denied ? '禁止' : value === 'not-used' ? '未使用' : '本地白名单';
        return (
          <span className="perm-chip" key={item.key} title={`${item.label}：${value}`}>
            {item.label} · {label}
          </span>
        );
      })}
    </div>
  );
}
