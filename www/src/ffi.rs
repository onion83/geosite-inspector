//! libgeosite owns all database memory. Only copied strings cross the callback boundary.
use libloading::Library;
use serde::Serialize;
use std::{
    collections::{BTreeMap, BTreeSet, HashMap},
    ffi::{c_char, c_int, c_void, CStr, CString},
    panic::{catch_unwind, AssertUnwindSafe},
    path::{Path, PathBuf},
    ptr::NonNull,
    sync::Arc,
    time::{Instant, SystemTime, UNIX_EPOCH},
};

const TYPE_NAMES: [&str; 4] = ["keyword", "regexp", "domain", "full"];
#[repr(C)]
struct Error {
    message: [c_char; 256],
}
impl Error {
    fn new() -> Self {
        Self { message: [0; 256] }
    }
    fn text(&self) -> String {
        unsafe {
            CStr::from_ptr(self.message.as_ptr())
                .to_string_lossy()
                .into_owned()
        }
    }
}
#[repr(C)]
struct RuleView {
    group: *const c_char,
    kind: c_int,
    value: *const c_char,
    attributes: *const *const c_char,
    attribute_count: usize,
}
type GroupCallback = unsafe extern "C" fn(*const c_char, u32, *mut c_void) -> c_int;
type RuleCallback = unsafe extern "C" fn(*const RuleView, *mut c_void) -> c_int;
type Open = unsafe extern "C" fn(*const c_char, *mut Error) -> *mut c_void;
type Close = unsafe extern "C" fn(*mut c_void);
type Acquire = unsafe extern "C" fn(*mut c_void) -> *mut c_void;
type Release = unsafe extern "C" fn(*mut c_void);
type Count = unsafe extern "C" fn(*const c_void) -> usize;
type GroupName = unsafe extern "C" fn(*const c_void, usize) -> *const c_char;
type Search = unsafe extern "C" fn(
    *const c_void,
    c_int,
    *const c_char,
    *const c_char,
    Option<GroupCallback>,
    *mut c_void,
    *mut Error,
) -> c_int;
type Visit = unsafe extern "C" fn(
    *const c_void,
    *const c_char,
    Option<RuleCallback>,
    *mut c_void,
    *mut Error,
) -> c_int;
type SearchRules = unsafe extern "C" fn(
    *const c_void,
    c_int,
    *const c_char,
    *const c_char,
    Option<RuleCallback>,
    *mut c_void,
    *mut Error,
) -> c_int;

pub struct Api {
    // Kept alive until every Database (and its pinned calls) has been dropped.
    _library: Library,
    open: Open,
    close: Close,
    acquire: Acquire,
    release: Release,
    group_count: Count,
    rule_count: Count,
    group_name: GroupName,
    search: Search,
    visit: Visit,
    search_rules: SearchRules,
}
impl Api {
    pub fn load(explicit: Option<&Path>) -> Result<Arc<Self>, String> {
        let filename = if cfg!(windows) {
            "geosite.dll"
        } else if cfg!(target_os = "macos") {
            "libgeosite.dylib"
        } else {
            "libgeosite.so"
        };
        let paths = if let Some(path) = explicit {
            vec![path.to_path_buf()]
        } else {
            let mut paths = Vec::new();
            if let Some(path) = std::env::var_os("GEOSITE_LIB") {
                paths.push(PathBuf::from(path));
            }
            if let Ok(exe) = std::env::current_exe() {
                if let Some(parent) = exe.parent() {
                    paths.push(parent.join(filename));
                }
            }
            paths.push(
                Path::new(env!("CARGO_MANIFEST_DIR"))
                    .join("../build")
                    .join(filename),
            );
            paths
        };
        let mut errors = Vec::new();
        for path in paths {
            // Loading a native library is a trusted operator/startup choice, never an HTTP input.
            let library = match unsafe { Library::new(&path) } {
                Ok(v) => v,
                Err(e) => {
                    errors.push(format!("{}: {e}", path.display()));
                    continue;
                }
            };
            unsafe {
                macro_rules! symbol {
                    ($name:literal, $kind:ty) => {
                        *library
                            .get::<$kind>(concat!($name, "\0").as_bytes())
                            .map_err(|e| {
                                format!(
                                    "{} 缺少 {}：{e}；请先运行 make 构建匹配版本",
                                    path.display(),
                                    $name
                                )
                            })?
                    };
                }
                let api = Self {
                    open: symbol!("gs_open", Open),
                    close: symbol!("gs_close", Close),
                    acquire: symbol!("gs_acquire", Acquire),
                    release: symbol!("gs_release", Release),
                    group_count: symbol!("gs_group_count", Count),
                    rule_count: symbol!("gs_rule_count", Count),
                    group_name: symbol!("gs_group_name", GroupName),
                    search: symbol!("gs_search", Search),
                    visit: symbol!("gs_visit_rules", Visit),
                    search_rules: symbol!("gs_search_rules", SearchRules),
                    _library: library,
                };
                return Ok(Arc::new(api));
            }
        }
        Err(format!(
            "无法加载 libgeosite，请先 make 或使用 --lib PATH：\n{}",
            errors.join("\n")
        ))
    }
}
#[derive(Clone, Serialize)]
pub struct Source {
    pub id: String,
    pub name: String,
    pub filename: String,
    pub bytes: u64,
}
#[derive(Clone, Serialize)]
pub struct Summary {
    pub revision: u64,
    pub source: Source,
    pub group_count: usize,
    pub rule_count: usize,
    pub type_counts: BTreeMap<String, usize>,
    pub loaded_at: u64,
    pub load_ms: f64,
}
#[derive(Clone, Serialize)]
pub struct Group {
    pub name: String,
    pub rule_count: usize,
    pub types: BTreeMap<String, usize>,
    pub attributes: Vec<String>,
}
pub struct Database {
    api: Arc<Api>,
    raw: NonNull<c_void>,
    pub summary: Summary,
    pub groups: Vec<Group>,
}
// SAFETY: libgeosite explicitly supports concurrent acquire/search/visit/release.
// No reload/close is called on this handle until the last Arc is gone.
// The startup Database is immutable, and every in-flight call retains its Arc.
unsafe impl Send for Database {}
unsafe impl Sync for Database {}
impl Drop for Database {
    fn drop(&mut self) {
        unsafe {
            (self.api.close)(self.raw.as_ptr());
        }
    }
}
struct Pinned<'a> {
    database: &'a Database,
    raw: NonNull<c_void>,
}
impl Drop for Pinned<'_> {
    fn drop(&mut self) {
        unsafe {
            (self.database.api.release)(self.raw.as_ptr());
        }
    }
}
struct Stats {
    index: HashMap<String, usize>,
    groups: Vec<Group>,
    attributes: Vec<BTreeSet<String>>,
    failed: bool,
}
unsafe extern "C" fn stats_callback(view: *const RuleView, context: *mut c_void) -> c_int {
    let ctx = &mut *(context as *mut Stats);
    match catch_unwind(AssertUnwindSafe(|| {
        let v = &*view;
        if !(0..4).contains(&v.kind)
            || v.attribute_count > 128
            || (v.attribute_count > 0 && v.attributes.is_null())
        {
            ctx.failed = true;
            return 1;
        }
        let group = CStr::from_ptr(v.group).to_string_lossy();
        let Some(&i) = ctx.index.get(group.as_ref()) else {
            ctx.failed = true;
            return 1;
        };
        ctx.groups[i].rule_count += 1;
        *ctx.groups[i]
            .types
            .entry(TYPE_NAMES[v.kind as usize].to_owned())
            .or_default() += 1;
        for j in 0..v.attribute_count {
            let attr = CStr::from_ptr(*v.attributes.add(j)).to_string_lossy();
            if !ctx.attributes[i].contains(attr.as_ref()) {
                ctx.attributes[i].insert(attr.into_owned());
            }
        }
        0
    })) {
        Ok(v) => v,
        Err(_) => {
            ctx.failed = true;
            1
        }
    }
}
impl Database {
    fn pin(&self) -> Result<Pinned<'_>, String> {
        let raw = NonNull::new(unsafe { (self.api.acquire)(self.raw.as_ptr()) })
            .ok_or("无法取得数据库快照")?;
        Ok(Pinned {
            database: self,
            raw,
        })
    }
    pub fn open(api: Arc<Api>, path: &Path, source: Source) -> Result<Self, String> {
        let begin = Instant::now();
        let path = CString::new(path.to_str().ok_or("数据库路径不是 UTF-8")?)
            .map_err(|_| "数据库路径包含 NUL")?;
        let mut error = Error::new();
        let raw = NonNull::new(unsafe { (api.open)(path.as_ptr(), &mut error) })
            .ok_or_else(|| error.text())?;
        let mut db = Self {
            api,
            raw,
            groups: Vec::new(),
            summary: Summary {
                revision: 0,
                source,
                group_count: 0,
                rule_count: 0,
                type_counts: BTreeMap::new(),
                loaded_at: SystemTime::now()
                    .duration_since(UNIX_EPOCH)
                    .unwrap_or_default()
                    .as_secs(),
                load_ms: 0.0,
            },
        };
        let (groups, total_rules) = {
            let snapshot = db.pin()?;
            let n = unsafe { (db.api.group_count)(snapshot.raw.as_ptr()) };
            let total = unsafe { (db.api.rule_count)(snapshot.raw.as_ptr()) };
            if n > 100_000 || total > 2_000_000 {
                return Err("不兼容的 libgeosite 计数上限".into());
            }
            let mut stats = Stats {
                index: HashMap::new(),
                groups: Vec::with_capacity(n),
                attributes: Vec::with_capacity(n),
                failed: false,
            };
            for i in 0..n {
                let name = unsafe { (db.api.group_name)(snapshot.raw.as_ptr(), i) };
                if name.is_null() {
                    return Err("libgeosite 返回了无效分类".into());
                }
                let name = unsafe { CStr::from_ptr(name).to_string_lossy().into_owned() };
                stats.index.insert(name.clone(), i);
                stats.groups.push(Group {
                    name,
                    rule_count: 0,
                    types: BTreeMap::new(),
                    attributes: Vec::new(),
                });
                stats.attributes.push(BTreeSet::new());
            }
            let count = unsafe {
                (db.api.visit)(
                    snapshot.raw.as_ptr(),
                    std::ptr::null(),
                    Some(stats_callback),
                    &mut stats as *mut _ as *mut c_void,
                    &mut error,
                )
            };
            if count < 0 {
                return Err(error.text());
            }
            if stats.failed || count as usize != total {
                return Err("分类统计未完整加载".into());
            }
            for (group, attrs) in stats.groups.iter_mut().zip(stats.attributes) {
                group.attributes = attrs.into_iter().collect();
            }
            (stats.groups, total)
        };
        for group in &groups {
            for (kind, count) in &group.types {
                *db.summary.type_counts.entry(kind.clone()).or_default() += count;
            }
        }
        db.summary.group_count = groups.len();
        db.summary.rule_count = total_rules;
        db.summary.load_ms = begin.elapsed().as_secs_f64() * 1000.0;
        db.groups = groups;
        Ok(db)
    }
    pub fn search(
        &self,
        query: &str,
        mode: &str,
        tag: Option<&str>,
        offset: usize,
        limit: usize,
    ) -> Result<Page, String> {
        let kind = mode_number(mode)?;
        if query.is_empty() || query.len() > 8192 {
            return Err("请输入 1–8192 字节的查询内容".into());
        }
        if kind == 0 || kind == 1 {
            return self.rules(Some(query), mode, tag, None, offset, limit);
        }
        let query = cstring(query)?;
        let selector = tag.map(cstring).transpose()?;
        let snapshot = self.pin()?;
        let mut error = Error::new();
        let mut ctx = GroupResults {
            offset,
            limit,
            seen: 0,
            items: Vec::new(),
            failed: false,
        };
        let n = unsafe {
            (self.api.search)(
                snapshot.raw.as_ptr(),
                kind,
                query.as_ptr(),
                selector.as_ref().map_or(std::ptr::null(), |s| s.as_ptr()),
                Some(group_callback),
                &mut ctx as *mut _ as *mut c_void,
                &mut error,
            )
        };
        if n < 0 {
            return Err(error.text());
        }
        if ctx.failed {
            return Err("分类结果回调失败".into());
        }
        let has_more = ctx.seen > offset + ctx.items.len();
        Ok(Page {
            kind: "groups",
            revision: self.summary.revision,
            results: ctx.items,
            total: Some(ctx.seen),
            has_more,
            next_offset: has_more.then_some(offset + limit),
        })
    }
    pub fn rules(
        &self,
        query: Option<&str>,
        mode: &str,
        tag: Option<&str>,
        rule_type: Option<&str>,
        offset: usize,
        limit: usize,
    ) -> Result<Page, String> {
        let type_filter = match rule_type {
            None | Some("all") => None,
            Some(s) => {
                let t = mode_number(s)?;
                Some(t)
            }
        };
        let selector = tag.map(cstring).transpose()?;
        let pattern = query.filter(|q| !q.is_empty()).map(cstring).transpose()?;
        let snapshot = self.pin()?;
        let mut error = Error::new();
        let mut ctx = RuleResults {
            offset,
            limit,
            seen: 0,
            items: Vec::new(),
            has_more: false,
            failed: false,
            type_filter,
        };
        let n = unsafe {
            let ptr = &mut ctx as *mut _ as *mut c_void;
            let selector = selector.as_ref().map_or(std::ptr::null(), |s| s.as_ptr());
            if let Some(pattern) = pattern.as_ref() {
                let kind = mode_number(mode)?;
                if kind != 0 && kind != 1 {
                    return Err("规则内容检索仅支持 keyword/regexp".into());
                }
                (self.api.search_rules)(
                    snapshot.raw.as_ptr(),
                    kind,
                    pattern.as_ptr(),
                    selector,
                    Some(rule_callback),
                    ptr,
                    &mut error,
                )
            } else {
                (self.api.visit)(
                    snapshot.raw.as_ptr(),
                    selector,
                    Some(rule_callback),
                    ptr,
                    &mut error,
                )
            }
        };
        if n < 0 {
            return Err(error.text());
        }
        if ctx.failed {
            return Err("规则结果回调失败".into());
        }
        Ok(Page {
            kind: "rules",
            revision: self.summary.revision,
            total: (!ctx.has_more).then_some(ctx.seen),
            has_more: ctx.has_more,
            next_offset: ctx.has_more.then_some(offset + limit),
            results: ctx.items,
        })
    }
}
fn cstring(s: &str) -> Result<CString, String> {
    CString::new(s).map_err(|_| "输入不能包含 NUL 字符".into())
}
pub fn mode_number(mode: &str) -> Result<c_int, String> {
    match mode {
        "keyword" => Ok(0),
        "regexp" => Ok(1),
        "domain" => Ok(2),
        "full" => Ok(3),
        "all" => Ok(4),
        _ => Err("未知查询模式".into()),
    }
}
#[derive(Serialize)]
pub struct Page {
    pub kind: &'static str,
    pub revision: u64,
    pub results: Vec<Hit>,
    pub total: Option<usize>,
    pub has_more: bool,
    pub next_offset: Option<usize>,
}
#[derive(Serialize)]
#[serde(untagged)]
pub enum Hit {
    Group {
        group: String,
        types: Vec<String>,
    },
    Rule {
        group: String,
        kind: String,
        value: String,
        attributes: Vec<String>,
    },
}
struct GroupResults {
    offset: usize,
    limit: usize,
    seen: usize,
    items: Vec<Hit>,
    failed: bool,
}
unsafe extern "C" fn group_callback(name: *const c_char, mask: u32, context: *mut c_void) -> c_int {
    let ctx = &mut *(context as *mut GroupResults);
    match catch_unwind(AssertUnwindSafe(|| {
        let i = ctx.seen;
        ctx.seen += 1;
        if i >= ctx.offset && ctx.items.len() < ctx.limit {
            ctx.items.push(Hit::Group {
                group: CStr::from_ptr(name).to_string_lossy().into_owned(),
                types: TYPE_NAMES
                    .iter()
                    .enumerate()
                    .filter(|(i, _)| mask & (1u32 << i) != 0)
                    .map(|(_, v)| (*v).to_owned())
                    .collect(),
            });
        }
        0
    })) {
        Ok(v) => v,
        Err(_) => {
            ctx.failed = true;
            1
        }
    }
}
struct RuleResults {
    offset: usize,
    limit: usize,
    seen: usize,
    items: Vec<Hit>,
    has_more: bool,
    failed: bool,
    type_filter: Option<c_int>,
}
unsafe extern "C" fn rule_callback(view: *const RuleView, context: *mut c_void) -> c_int {
    let ctx = &mut *(context as *mut RuleResults);
    match catch_unwind(AssertUnwindSafe(|| {
        let view = &*view;
        if !(0..4).contains(&view.kind)
            || view.attribute_count > 128
            || (view.attribute_count > 0 && view.attributes.is_null())
        {
            ctx.failed = true;
            return 1;
        }
        if ctx.type_filter.is_some_and(|t| t != view.kind) {
            return 0;
        }
        let i = ctx.seen;
        ctx.seen += 1;
        if i < ctx.offset {
            return 0;
        }
        if ctx.items.len() == ctx.limit {
            ctx.has_more = true;
            return 1;
        }
        let attributes = (0..view.attribute_count)
            .map(|i| {
                CStr::from_ptr(*view.attributes.add(i))
                    .to_string_lossy()
                    .into_owned()
            })
            .collect();
        ctx.items.push(Hit::Rule {
            group: CStr::from_ptr(view.group).to_string_lossy().into_owned(),
            kind: TYPE_NAMES[view.kind as usize].to_owned(),
            value: CStr::from_ptr(view.value).to_string_lossy().into_owned(),
            attributes,
        });
        0
    })) {
        Ok(v) => v,
        Err(_) => {
            ctx.failed = true;
            1
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn ffi_matches_and_pagination() {
        let api = Api::load(None).expect("run make before cargo test");
        let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("../build/cli.dat");
        let source = Source {
            id: "test".into(),
            name: "test".into(),
            filename: "cli.dat".into(),
            bytes: std::fs::metadata(&path).unwrap().len(),
        };
        let mut db = Database::open(api, &path, source).unwrap();
        db.summary.revision = 7;
        assert_eq!(db.summary.group_count, 2);
        assert_eq!(db.summary.rule_count, 5);
        let page = db.search("google.com", "all", Some("gfw"), 0, 100).unwrap();
        assert_eq!(page.total, Some(1));
        let page = db.search("GOOGLE", "keyword", Some("gfw"), 0, 2).unwrap();
        assert!(page.has_more);
        assert_eq!(page.results.len(), 2);
        assert_eq!(page.revision, 7);
        let page = db.search("GOOGLE", "keyword", Some("gfw"), 2, 2).unwrap();
        assert!(!page.has_more);
        assert_eq!(page.results.len(), 1);
        let page = db
            .search("^google[.]com$", "regexp", Some("gfw@cn"), 0, 100)
            .unwrap();
        assert_eq!(page.results.len(), 1);
        assert!(db.search("[", "regexp", None, 0, 100).is_err());
        assert!(db
            .search("https://google.com", "all", None, 0, 100)
            .is_err());
        assert!(
            db.rules(None, "keyword", Some("gfw"), Some("full"), 0, 10)
                .unwrap()
                .results
                .len()
                == 1
        );
        assert!(db
            .search("google", "keyword", Some("missing"), 0, 100)
            .is_err());
    }
}
