// SPDX-License-Identifier: GPL-2.0-only
// Resolve existing installations before consulting the packaged manifest.
// An empty result denotes a deliberate Alpine boot. Only undefined permits extraction.
export function installedDesktop(files: string[], selected: string, bundled: string[], prepared: boolean,
  explicit: boolean): string | undefined {
  const alpine = files.includes('harmosail-alpine.ext4') || files.includes('harmosail-data.ext4');
  if (!explicit && selected && !bundled.includes(selected)) {
    if (!files.includes(selected)) throw new Error('找不到上次使用的启动盘，已停止自动初始化。');
    return selected;
  }
  const existing = bundled.filter((name: string) => files.some((file: string) => file === name ||
    file.startsWith(name + '.') || file.startsWith('.linux-' + name + '-')));
  if (!explicit && !selected && alpine) {
    if (!files.includes('harmosail-alpine.ext4') || !files.includes('harmosail-data.ext4'))
      throw new Error('Alpine 磁盘不完整，已停止自动初始化。');
    return '';
  }
  if (bundled.includes(selected)) return selected;
  if (existing.length === 1) return existing[0];
  if (existing.length > 1 || prepared) throw new Error('无法确认上次使用的 Debian，已保留现有磁盘。');
  if (!explicit && files.some((name: string) => /^harmosail-vm-.*\.(img|erofs|android)(\.state\.ext4)?$/.test(name)))
    throw new Error('发现未选择的旧启动盘，已停止自动初始化。');
  return undefined;
}
