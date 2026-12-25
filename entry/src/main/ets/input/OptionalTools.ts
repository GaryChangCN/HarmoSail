// SPDX-License-Identifier: GPL-2.0-only
export interface OptionalTool {
  name: string;
  description: string;
}

export const optionalTools: OptionalTool[] = [
  { name: 'tmux', description: '终端分屏与会话管理' },
  { name: 'vim', description: '文本编辑器' },
  { name: 'htop', description: '查看进程与资源占用' },
  { name: 'ncdu', description: '按目录分析磁盘占用' },
  { name: 'tree', description: '显示目录树' },
  { name: 'wget', description: '下载文件' },
  { name: 'zip', description: '命令行压缩文件' },
  { name: 'rsync', description: '同步文件和目录' },
  { name: 'ripgrep', description: '搜索文本内容（rg）' },
  { name: 'fd-find', description: '按名称查找文件（fdfind）' },
  { name: 'fzf', description: '交互式模糊查找' },
  { name: 'zsh', description: '另一种 Shell，保留原登录设置' },
  { name: 'python3-pip', description: 'Python 软件包安装工具' },
  { name: 'python3-venv', description: '创建 Python 虚拟环境' }
];

export function installList(selected: string[], installed: string[]): string[] {
  return optionalTools.map((item: OptionalTool) => item.name)
    .filter((name: string) => selected.includes(name) && !installed.includes(name));
}
