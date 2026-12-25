// SPDX-License-Identifier: GPL-2.0-only
export interface HomeRule {
  path: string;
  checked: boolean;
}

export interface HomeEntry {
  name: string;
  directory: boolean;
  size: number;
}

export interface HomeRequest {
  action: string;
  token: number;
  path?: string;
  after?: string;
  hidden?: boolean;
  rules?: HomeRule[];
  offset?: number;
}

export interface HomeReply {
  action: string;
  token: number;
  entries?: HomeEntry[];
  after?: string;
  data?: string;
  offset?: number;
  digest?: string;
  skipped?: boolean;
}

export interface HomeRow {
  path: string;
  depth: number;
  title: string;
  directory: boolean;
  expanded: boolean;
  size: number;
  after?: string;
}

// Paths are relative to HOME. Only record changes to the inherited selection,
// so collapsing a branch or paging through a large directory cannot change it.
function included(rules: HomeRule[], path: string): boolean {
  let checked = false;
  let depth = -1;
  for (const rule of rules) {
    if ((rule.path === path || path.startsWith(rule.path + '/')) && rule.path.length > depth) {
      depth = rule.path.length;
      checked = rule.checked;
    }
  }
  return checked;
}

export function selectionState(rules: HomeRule[], path: string): string {
  if (rules.some((rule: HomeRule) => rule.path.startsWith(path + '/'))) return 'partial';
  return included(rules, path) ? 'checked' : 'empty';
}

export function toggleSelection(rules: HomeRule[], path: string): HomeRule[] {
  const checked = selectionState(rules, path) !== 'checked';
  const result = rules.filter((rule: HomeRule) => rule.path !== path && !rule.path.startsWith(path + '/'));
  if (included(result, path) !== checked) result.push({ path: path, checked: checked });
  return result;
}

export function collapseHome(rows: HomeRow[], index: number): HomeRow[] {
  const branch = rows[index];
  let next = index + 1;
  while (next < rows.length && rows[next].depth > branch.depth) next++;
  const result = rows.slice();
  result.splice(index, next - index, { path: branch.path, depth: branch.depth, title: branch.title,
    size: branch.size, directory: true, expanded: false });
  return result;
}

export function insertHomePage(rows: HomeRow[], index: number, path: string,
  entries: HomeEntry[], after: string): HomeRow[] {
  const result = rows.slice();
  const depth = path === '' ? 0 : path.split('/').length;
  const children = entries.map((item: HomeEntry): HomeRow => {
    return { path: path ? path + '/' + item.name : item.name, depth: depth, title: item.name,
      directory: item.directory, size: item.size, expanded: false };
  });
  if (after || (!entries.length && path)) {
    children.push({ path: path, depth: depth, title: after ? '加载更多' : '没有可显示的文件',
      directory: false, size: 0, expanded: false, after: after });
  }
  if (index < 0) return children;
  const row = rows[index];
  if (row.after !== undefined) {
    result.splice(index, 1, ...children);
  } else {
    result.splice(index, 1, { path: row.path, depth: row.depth, title: row.title,
      size: row.size, directory: true, expanded: true }, ...children);
  }
  return result;
}

// Native serial writes are atomic up to 4096 bytes. Never split a surrogate
// pair or enqueue a partial command longer than the guest broker's line limit.
export function homeFrames(request: HomeRequest): string[] {
  const json = JSON.stringify(request);
  const line = '{"op":"home",' + json.slice(1) + '\n';
  const ascii = line.replace(/[^\x00-\x7f]/g, (c: string) => '\\u' + c.charCodeAt(0).toString(16).padStart(4, '0'));
  if (ascii.length > 60000) return [];
  const frames: string[] = [];
  for (let start = 0; start < ascii.length; start += 3000) frames.push(ascii.slice(start, start + 3000));
  return frames;
}
