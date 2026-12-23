use crate::ffi::{Database, Page};
use axum::{
    extract::{Query, Request, State},
    http::{header, HeaderValue, Method, StatusCode, Uri},
    middleware::{self, Next},
    response::{IntoResponse, Response},
    routing::get,
    Json, Router,
};
use serde::{Deserialize, Serialize};
use serde_json::json;
use std::{
    sync::Arc,
    time::{Duration, Instant},
};
use tokio::sync::Semaphore;

pub struct App {
    database: Arc<Database>,
    queries: Arc<Semaphore>,
}
impl App {
    pub fn new(mut database: Database) -> Arc<Self> {
        database.summary.revision = 1;
        Arc::new(Self {
            database: Arc::new(database),
            queries: Arc::new(Semaphore::new(4)),
        })
    }
}
#[derive(Debug)]
pub struct ApiError {
    status: StatusCode,
    message: String,
}
impl ApiError {
    fn new(status: StatusCode, message: impl Into<String>) -> Self {
        Self {
            status,
            message: message.into(),
        }
    }
    fn bad(message: impl Into<String>) -> Self {
        Self::new(StatusCode::BAD_REQUEST, message)
    }
    fn internal(message: impl Into<String>) -> Self {
        Self::new(StatusCode::INTERNAL_SERVER_ERROR, message)
    }
}
impl IntoResponse for ApiError {
    fn into_response(self) -> Response {
        (self.status, Json(json!({"error":self.message}))).into_response()
    }
}

pub fn router(state: Arc<App>) -> Router {
    Router::new()
        .route("/", get(index))
        .route("/app.css", get(css))
        .route("/app.js", get(js))
        .route("/favicon.svg", get(favicon))
        .route("/api/status", get(status))
        .route("/api/groups", get(groups))
        .route("/api/search", get(search))
        .route("/api/rules", get(rules))
        .layer(middleware::from_fn(headers))
        .with_state(state)
}
async fn index() -> impl IntoResponse {
    (
        [(header::CONTENT_TYPE, "text/html; charset=utf-8")],
        include_str!("../static/index.html"),
    )
}
async fn css() -> impl IntoResponse {
    (
        [(header::CONTENT_TYPE, "text/css; charset=utf-8")],
        include_str!("../static/app.css"),
    )
}
async fn js() -> impl IntoResponse {
    (
        [(header::CONTENT_TYPE, "text/javascript; charset=utf-8")],
        include_str!("../static/app.js"),
    )
}
async fn favicon() -> impl IntoResponse {
    (
        [(header::CONTENT_TYPE, "image/svg+xml")],
        include_str!("../static/favicon.svg"),
    )
}
async fn headers(request: Request, next: Next) -> Response {
    // The service has no mutation endpoints and never consumes an upload body.
    if request.method() != Method::GET && request.method() != Method::HEAD {
        return ApiError::new(StatusCode::METHOD_NOT_ALLOWED, "此服务仅提供只读查询")
            .into_response();
    }
    if request.uri().path().starts_with("/api/")
        && request
            .headers()
            .get("sec-fetch-site")
            .and_then(|v| v.to_str().ok())
            .is_some_and(|v| v == "cross-site" || v == "same-site")
    {
        return ApiError::new(StatusCode::FORBIDDEN, "不允许跨站访问此本地服务").into_response();
    }
    if let Some(origin) = request.headers().get(header::ORIGIN) {
        let same = origin
            .to_str()
            .ok()
            .and_then(|s| s.parse::<Uri>().ok())
            .and_then(|origin| {
                Some(
                    origin
                        .authority()?
                        .as_str()
                        .eq_ignore_ascii_case(request.headers().get(header::HOST)?.to_str().ok()?),
                )
            })
            .unwrap_or(false);
        if !same {
            return ApiError::new(StatusCode::FORBIDDEN, "不允许跨站访问此本地服务")
                .into_response();
        }
    }
    let mut response = next.run(request).await;
    let h = response.headers_mut();
    h.insert(header::CACHE_CONTROL, HeaderValue::from_static("no-store"));
    h.insert(
        "x-content-type-options",
        HeaderValue::from_static("nosniff"),
    );
    h.insert("referrer-policy", HeaderValue::from_static("no-referrer"));
    h.insert("content-security-policy",HeaderValue::from_static("default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data:; connect-src 'self'; base-uri 'none'; frame-ancestors 'none'"));
    response
}
async fn status(State(state): State<Arc<App>>) -> Json<serde_json::Value> {
    Json(json!({"loaded":true,"readonly":true,"database":state.database.summary}))
}
#[derive(Default, Deserialize)]
struct GroupQuery {
    #[serde(default)]
    filter: String,
    #[serde(default)]
    offset: usize,
    limit: Option<usize>,
}
fn pagination(offset: usize, limit: Option<usize>) -> Result<usize, ApiError> {
    let limit = limit.unwrap_or(100);
    if offset > 2_000_000 || !(1..=500).contains(&limit) {
        return Err(ApiError::bad(
            "offset 最大为 2000000；limit 必须在 1–500 之间",
        ));
    }
    Ok(limit)
}
async fn groups(
    State(state): State<Arc<App>>,
    Query(params): Query<GroupQuery>,
) -> Result<Json<serde_json::Value>, ApiError> {
    if params.filter.len() > 512 {
        return Err(ApiError::bad("分类筛选内容过长"));
    }
    let limit = pagination(params.offset, params.limit)?;
    let db = Arc::clone(&state.database);
    let filter = params.filter.to_ascii_lowercase();
    let matching: Vec<_> = db
        .groups
        .iter()
        .filter(|g| g.name.contains(&filter))
        .collect();
    let total = matching.len();
    let results: Vec<_> = matching
        .into_iter()
        .skip(params.offset)
        .take(limit)
        .collect();
    let has_more = params.offset + results.len() < total;
    Ok(Json(
        json!({"revision":db.summary.revision,"results":results,"total":total,"has_more":has_more,"next_offset":has_more.then_some(params.offset+limit)}),
    ))
}
#[derive(Default, Deserialize)]
struct SearchQuery {
    #[serde(default)]
    query: String,
    mode: Option<String>,
    tag: Option<String>,
    rule_type: Option<String>,
    #[serde(default)]
    offset: usize,
    limit: Option<usize>,
}
#[derive(Serialize)]
struct SearchResponse {
    #[serde(flatten)]
    page: Page,
    elapsed_ms: f64,
}
async fn with_database<T, F>(state: &Arc<App>, work: F) -> Result<T, ApiError>
where
    T: Send + 'static,
    F: FnOnce(&Database) -> Result<T, String> + Send + 'static,
{
    let permit = tokio::time::timeout(
        Duration::from_secs(5),
        state.queries.clone().acquire_owned(),
    )
    .await
    .map_err(|_| ApiError::new(StatusCode::SERVICE_UNAVAILABLE, "查询任务较多，请稍后重试"))?
    .map_err(|_| ApiError::internal("查询服务已关闭"))?;
    // Read current only after obtaining a worker slot; queued requests do not retain generations.
    let db = Arc::clone(&state.database);
    tokio::task::spawn_blocking(move || {
        let _permit = permit;
        work(&db)
    })
    .await
    .map_err(|_| ApiError::internal("查询任务执行失败"))?
    .map_err(|e| {
        if e.contains("out of memory") || e.contains("回调失败") {
            ApiError::internal(e)
        } else if e.contains("regexp matching failed") {
            ApiError::new(StatusCode::UNPROCESSABLE_ENTITY, e)
        } else {
            ApiError::bad(e)
        }
    })
}
fn validate_query(p: &SearchQuery) -> Result<usize, ApiError> {
    if p.query.len() > 8192
        || p.query.contains('\0')
        || p.tag
            .as_ref()
            .is_some_and(|s| s.len() > 1024 || s.contains('\0'))
    {
        return Err(ApiError::bad("查询内容过长或包含 NUL 字符"));
    }
    pagination(p.offset, p.limit)
}
async fn search(
    State(state): State<Arc<App>>,
    Query(p): Query<SearchQuery>,
) -> Result<Json<SearchResponse>, ApiError> {
    let limit = validate_query(&p)?;
    let result = with_database(&state, move |db| {
        let begin = Instant::now();
        let page = db.search(
            &p.query,
            p.mode.as_deref().unwrap_or("all"),
            p.tag.as_deref().filter(|s| !s.is_empty()),
            p.offset,
            limit,
        )?;
        Ok(SearchResponse {
            page,
            elapsed_ms: begin.elapsed().as_secs_f64() * 1000.0,
        })
    })
    .await?;
    Ok(Json(result))
}
async fn rules(
    State(state): State<Arc<App>>,
    Query(p): Query<SearchQuery>,
) -> Result<Json<SearchResponse>, ApiError> {
    if !matches!(p.mode.as_deref().unwrap_or("keyword"), "keyword" | "regexp") {
        return Err(ApiError::bad("规则内容检索仅支持 keyword/regexp"));
    }
    let limit = validate_query(&p)?;
    let result = with_database(&state, move |db| {
        let begin = Instant::now();
        let page = db.rules(
            Some(&p.query),
            p.mode.as_deref().unwrap_or("keyword"),
            p.tag.as_deref().filter(|s| !s.is_empty()),
            p.rule_type.as_deref(),
            p.offset,
            limit,
        )?;
        Ok(SearchResponse {
            page,
            elapsed_ms: begin.elapsed().as_secs_f64() * 1000.0,
        })
    })
    .await?;
    Ok(Json(result))
}
