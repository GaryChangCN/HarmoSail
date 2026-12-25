// SPDX-License-Identifier: GPL-2.0-only
const retained = 512 * 1024;
const truncated = '[启动日志过长，仅保留末尾 512 Ki 个字符]\n';

export function appendBootLog(previous: string, text: string): string {
  const joined = previous + text;
  if (joined.length <= retained) return joined;
  let begin = joined.length - retained;
  if (joined.charCodeAt(begin) >= 0xdc00 && joined.charCodeAt(begin) <= 0xdfff) begin++;
  return truncated + joined.slice(begin);
}

export function diagnosticText(version: string, status: string, reason: number, crash: string, logs?: string): string {
  const reasons = ['未知', '应用无响应', '正常退出', '原生代码崩溃', '脚本错误', '应用卡死',
    '性能管控', '资源管控', '应用升级'];
  const code = reason < 0 ? '未知' : reason.toString() + (reasons[reason] ? '（' + reasons[reason] + '）' : '');
  const lines: string[] = ['鸿舟 ' + version, '运行状态 · ' + status, '上次应用退出原因码 · ' + code];
  if (crash) lines.push(crash);
  if (logs !== undefined) lines.push('', '本次启动日志', logs || '暂无启动日志');
  return lines.join('\n');
}

// Do not include system dumps, registers or unrelated sessions.
export function crashExcerpt(reason: string, summary: string, time: number): string {
  const frames = summary.split('\n').filter((line: string) => /^\s*#\d+\s+/.test(line)).slice(0, 12);
  const title = '最近一次原生崩溃 · ' + new Date(time).toLocaleString();
  return [title, reason.split('\n')[0].slice(0, 256), ...frames].join('\n').slice(0, 4096);
}
