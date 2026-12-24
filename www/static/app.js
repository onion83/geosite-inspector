'use strict';
const $ = id => document.getElementById(id);
const state = { database: null, group: null, groupInfo: null, queryNext: null, groupNext: null, queryToken: 0, groupToken: 0, queryAbort: null, groupAbort: null, queryTimer: null, groupTimer: null };
const modeHelp = {
  all: ['域名归属', '例如 google.com', '输入实际域名，查询命中的全部分组。'],
  domain: ['域名后缀', '例如 google.com', '仅匹配数据库中的 domain 规则，包含主域及子域。'],
  full: ['精确域名', '例如 www.google.com', '仅匹配数据库中的 full 规则，不展开子域。'],
  keyword: ['关键词检索', '例如 google', '对所有类型的规则文本做子串检索，忽略 ASCII 大小写。'],
  regexp: ['正则检索', '例如 ^google[.]com$', '对原始规则文本进行正则检索；语法与 CLI 一致。']
};
function node(tag, className, text) { const e = document.createElement(tag); if (className) e.className = className; if (text !== undefined) e.textContent = text; return e; }
function number(value) { return Number(value).toLocaleString('zh-CN'); }
function size(bytes) { return bytes >= 1048576 ? `${(bytes / 1048576).toFixed(2)} MiB` : `${(bytes / 1024).toFixed(1)} KiB`; }
function empty(target, title, detail = '') { const fragment = $('empty-template').content.cloneNode(true); fragment.querySelector('strong').textContent = title; fragment.querySelector('p').textContent = detail; target.replaceChildren(fragment); }
function notice(message) { $('notice').hidden = !message; $('notice').classList.add('error'); $('notice-text').textContent = message || ''; }
async function api(path, signal) {
  const response = await fetch(path, { signal, headers: { Accept: 'application/json' } });
  const data = await response.json().catch(() => ({ error: `服务返回 HTTP ${response.status}` }));
  if (!response.ok) throw new Error(data.error || `请求失败：HTTP ${response.status}`);
  return data;
}
function params(values) { const out = new URLSearchParams(); for (const [key, value] of Object.entries(values)) if (value !== undefined && value !== null && value !== '') out.set(key, String(value)); return out.toString(); }
function syncSearchButton() { $('search-button').disabled = !state.database || !$('query').value.trim(); }
function setMode() { const help = modeHelp[$('mode').value]; $('query-mode-label').textContent = help[0]; $('query').placeholder = help[1]; $('mode-help').textContent = help[2]; }
function badge(type) { return node('span', `type-badge ${type}`, type); }
function attribute(name, group) { const b = node('button', 'attribute-chip', `@${name}`); b.type = 'button'; b.addEventListener('click', () => openGroup(`${group}@${name}`)); return b; }
function ruleRow(rule) {
  const row = node('div', 'rule-row'); const meta = node('div', 'rule-meta');
  const group = node('button', 'rule-group', rule.group); group.type = 'button'; group.addEventListener('click', () => openGroup(rule.group));
  meta.append(badge(rule.kind), group); for (const attr of rule.attributes) meta.append(attribute(attr, rule.group));
  row.append(meta, node('code', 'rule-value', rule.value)); return row;
}
function categoryRow(item) {
  const row = node('div', 'hit-group'); const button = node('button', '', item.group); button.type = 'button';
  button.title = '查看该分组的全部规则'; button.addEventListener('click', () => openGroup(item.group));
  const types = node('span', 'type-badges'); for (const type of item.types) types.append(badge(type));
  row.append(button, types); return row;
}
function updateUrl() { const url = new URL(location.href); for (const [key, value] of Object.entries({ q: $('query').value, mode: $('mode').value === 'all' ? '' : $('mode').value, tag: $('tag').value })) { if (value) url.searchParams.set(key, value); else url.searchParams.delete(key); } history.replaceState(null, '', url); }
async function search(append = false) {
  clearTimeout(state.queryTimer); state.queryAbort?.abort(); const token = ++state.queryToken;
  const query = $('query').value.trim(); const target = $('query-results'); $('query-more').hidden = true; syncSearchButton();
  if (!state.database) { empty(target, '数据库尚未连接', '请检查本地服务是否已加载 DAT 文件。'); return; }
  if (!query) { empty(target, '输入一个域名，开始查询', '也可以切换到关键词或正则模式，检索规则内容。'); $('query-summary').textContent = ''; return; }
  const offset = append ? state.queryNext : 0; if (offset === null) return;
  state.queryAbort = new AbortController(); target.classList.add('loading-state'); $('query-summary').textContent = '查询中…';
  try {
    const data = await api(`/api/search?${params({ query, mode: $('mode').value, tag: $('tag').value.trim(), offset, limit: 100 })}`, state.queryAbort.signal);
    if (token !== state.queryToken) return;
    if (!append) target.replaceChildren();
    if (!data.results.length && !append) empty(target, '没有找到匹配结果', '可尝试其他域名、调整分组，或使用关键词检索。');
    for (const item of data.results) target.append(data.kind === 'groups' ? categoryRow(item) : ruleRow(item));
    state.queryNext = data.next_offset; $('query-more').hidden = !data.has_more;
    const shown = offset + data.results.length; const count = data.total === null ? `已显示 ${number(shown)} 条` : `${number(data.total)} ${data.kind === 'groups' ? '个分组' : '条规则'}`;
    $('query-summary').textContent = `${count} · ${data.elapsed_ms.toFixed(2)} ms`; updateUrl();
  } catch (error) {
    if (error.name !== 'AbortError' && token === state.queryToken) { empty(target, '查询失败', error.message); $('query-summary').textContent = '请调整查询条件'; }
  } finally { if (token === state.queryToken) target.classList.remove('loading-state'); }
}
function scheduleSearch() { clearTimeout(state.queryTimer); state.queryAbort?.abort(); ++state.queryToken; syncSearchButton(); state.queryTimer = setTimeout(() => search(), 300); }
function groupRow(group) {
  const button = node('button', 'group-item'); button.type = 'button'; button.title = `查看 ${group.name} 的规则`;
  const icon = node('span', 'folder-icon'); icon.setAttribute('aria-hidden', 'true');
  const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg'); svg.setAttribute('viewBox', '0 0 24 24');
  const path = document.createElementNS('http://www.w3.org/2000/svg', 'path'); path.setAttribute('d', 'M3 7h7l2 2h9v10H3zM3 7V5h7l2 2'); svg.append(path); icon.append(svg);
  const attrs = node('span', 'group-attributes'); for (const attr of group.attributes.slice(0, 2)) attrs.append(node('span', '', `@${attr}`));
  button.append(icon, node('span', 'group-name', group.name), attrs, node('span', 'group-rules', number(group.rule_count)), node('span', 'chevron', '›'));
  button.addEventListener('click', () => openGroup(group.name, group)); return button;
}
async function loadGroups(append = false) {
  if (!state.database) return;
  state.groupAbort?.abort(); const token = ++state.groupToken; state.groupAbort = new AbortController();
  const target = $('group-results'); const offset = append ? state.groupNext : 0; if (offset === null) return;
  $('group-more').hidden = true; target.classList.add('loading-state');
  try {
    let data;
    if (state.group) data = await api(`/api/rules?${params({ tag: state.group, query: $('group-filter').value, mode: 'keyword', rule_type: $('rule-type').value, offset, limit: 100 })}`, state.groupAbort.signal);
    else data = await api(`/api/groups?${params({ filter: $('group-filter').value, offset, limit: 100 })}`, state.groupAbort.signal);
    if (token !== state.groupToken) return;
    if (!append) target.replaceChildren();
    if (!data.results.length && !append) empty(target, state.group ? '没有找到匹配规则' : '没有找到匹配分组', '试试缩短筛选内容，或清除类型限制。');
    for (const item of data.results) target.append(state.group ? ruleRow(item) : groupRow(item));
    state.groupNext = data.next_offset; $('group-more').hidden = !data.has_more; $('group-more').textContent = state.group ? '加载更多规则' : '加载更多分组';
    if (!state.group) { $('group-count').textContent = `${number(data.total)} 个分组`; $('groups-footnote').textContent = '选择分组查看规则，属性标签可继续筛选。'; }
    else { const shown = offset + data.results.length; $('groups-footnote').textContent = data.total === null ? `已显示 ${number(shown)} 条规则，可继续加载。` : `筛选命中 ${number(data.total)} 条规则。`; }
  } catch (error) { if (error.name !== 'AbortError' && token === state.groupToken) empty(target, '读取失败', error.message); }
  finally { if (token === state.groupToken) target.classList.remove('loading-state'); }
}
function openGroup(tag, info = null) {
  clearTimeout(state.groupTimer); state.group = tag; state.groupInfo = info; $('group-filter').value = ''; $('rule-type').value = 'all';
  $('groups-title').textContent = tag; $('groups-eyebrow').textContent = 'RULES'; $('group-count').hidden = true; $('group-back').hidden = false; $('rule-type').hidden = false;
  $('group-filter').placeholder = '在此分组中筛选规则文本'; $('group-filter-label').textContent = '筛选分组规则';
  const attrs = $('group-attributes'); attrs.replaceChildren();
  if (info) for (const name of info.attributes) attrs.append(attribute(name, info.name));
  attrs.hidden = !attrs.childElementCount; $('group-results').scrollTop = 0; loadGroups();
}
function backToGroups() {
  clearTimeout(state.groupTimer); state.group = null; state.groupInfo = null; $('group-filter').value = '';
  $('groups-title').textContent = '分组列表'; $('groups-eyebrow').textContent = 'CATEGORIES'; $('group-count').hidden = false; $('group-back').hidden = true; $('rule-type').hidden = true; $('group-attributes').hidden = true;
  $('group-filter').placeholder = '搜索分组名称，如 google、steam'; $('group-filter-label').textContent = '搜索分组名称'; loadGroups();
}
async function boot() {
  empty($('query-results'), '正在连接本地数据库', '读取服务启动时加载的数据。'); empty($('group-results'), '正在读取分组');
  const url = new URL(location.href); $('query').value = url.searchParams.get('q') || ''; $('tag').value = url.searchParams.get('tag') || ''; const mode = url.searchParams.get('mode'); if (mode && modeHelp[mode]) $('mode').value = mode;
  setMode();
  try {
    const status = await api('/api/status'); state.database = status.database;
    $('service-dot').classList.add('online'); $('service-label').textContent = '本地数据库 · 只读';
    const db = status.database; $('dataset-info').hidden = false; $('dataset-name').textContent = db.source.filename;
    $('dataset-detail').textContent = `${size(db.source.bytes)} · 加载于 ${new Date(db.loaded_at * 1000).toLocaleTimeString('zh-CN', { hour: '2-digit', minute: '2-digit' })}`;
    $('source-hint').textContent = '启动时加载 · 运行期间只读'; $('stat-groups').textContent = number(db.group_count); $('stat-rules').textContent = number(db.rule_count);
    for (const type of ['domain', 'full', 'regexp', 'keyword']) $(`stat-${type}`).textContent = number(db.type_counts[type] || 0);
    $('empty-source-note').hidden = true; syncSearchButton(); search(); loadGroups();
  } catch (error) {
    $('service-label').textContent = '连接失败'; notice(error.message);
    empty($('query-results'), '无法连接查询服务', '请确认 Rust 服务已启动并加载本地 DAT 文件，然后刷新页面。'); empty($('group-results'), '数据库不可用');
  }
}
$('search-form').addEventListener('submit', event => { event.preventDefault(); search(); });
$('query').addEventListener('input', scheduleSearch); $('tag').addEventListener('input', scheduleSearch);
$('mode').addEventListener('change', () => { setMode(); if ($('query').value.trim()) search(); });
$('query-more').addEventListener('click', () => search(true)); $('group-more').addEventListener('click', () => loadGroups(true)); $('group-back').addEventListener('click', backToGroups);
$('group-filter').addEventListener('input', () => { state.groupAbort?.abort(); ++state.groupToken; clearTimeout(state.groupTimer); state.groupTimer = setTimeout(() => loadGroups(), 220); });
$('rule-type').addEventListener('change', () => loadGroups()); $('notice-close').addEventListener('click', () => notice(''));
const themeKey = 'geosite-theme';
const themeMedia = window.matchMedia ? matchMedia('(prefers-color-scheme: dark)') : null;
function storedTheme() { try { return localStorage.getItem(themeKey); } catch (_) { return null; } }
function applyTheme(mode) {
  const dark = mode === 'dark' || (mode === 'system' && themeMedia?.matches);
  document.documentElement.dataset.theme = dark ? 'dark' : 'light';
  for (const button of document.querySelectorAll('[data-theme-choice]')) {
    button.setAttribute('aria-pressed', String(button.dataset.themeChoice === mode));
  }
  try { localStorage.setItem(themeKey, mode); } catch (_) {}
}
const initialTheme = storedTheme();
applyTheme(initialTheme === 'dark' || initialTheme === 'light' ? initialTheme : 'system');
for (const button of document.querySelectorAll('[data-theme-choice]')) {
  button.addEventListener('click', () => applyTheme(button.dataset.themeChoice));
}
themeMedia?.addEventListener?.('change', () => {
  const current = storedTheme();
  if (!current || current === 'system') applyTheme('system');
});
boot();
