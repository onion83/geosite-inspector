mod ffi;
mod server;
use std::{
    net::SocketAddr,
    path::{Path, PathBuf},
};

struct Options {
    listen: SocketAddr,
    library: Option<PathBuf>,
    file: PathBuf,
}
fn options() -> Result<Option<Options>, String> {
    let exe = std::env::current_exe().map_err(|e| e.to_string())?;
    let base = exe.parent().unwrap_or(Path::new("."));
    let mut opts = Options {
        listen: "127.0.0.1:9526".parse().unwrap(),
        library: None,
        file: base.join("geosite.dat"),
    };
    let mut args = std::env::args().skip(1);
    while let Some(arg) = args.next() {
        if arg == "--help" || arg == "-h" {
            println!("Usage: geosite-web [--listen 127.0.0.1:9526] [--file PATH] [--lib PATH]\n\nThe default database is geosite.dat beside the executable.\nThe default listener is local-only. The database is loaded once at startup. HTTP only supports read-only queries.");
            return Ok(None);
        }
        let value = args
            .next()
            .ok_or_else(|| format!("{arg} requires a value"))?;
        match arg.as_str() {
            "--listen" => {
                opts.listen = value
                    .parse()
                    .map_err(|_| "--listen must be an IP:port socket address".to_string())?
            }
            "--file" => opts.file = value.into(),
            "--lib" => opts.library = Some(value.into()),
            _ => return Err(format!("unknown option: {arg}")),
        }
    }
    Ok(Some(opts))
}
#[tokio::main]
async fn main() {
    if let Err(error) = run().await {
        eprintln!("{error}");
        std::process::exit(1);
    }
}
async fn run() -> Result<(), String> {
    let Some(opts) = options()? else {
        return Ok(());
    };
    let api = ffi::Api::load(opts.library.as_deref())?;
    let path = opts.file;
    let bytes = std::fs::metadata(&path)
        .map_err(|e| {
            format!(
                "无法读取启动数据库 {}：{e}。请使用 --file PATH 指定本地 DAT 文件。",
                path.display()
            )
        })?
        .len();
    let filename = path
        .file_name()
        .unwrap_or_default()
        .to_string_lossy()
        .into_owned();
    let source = ffi::Source {
        id: "local".into(),
        name: "本地文件".into(),
        filename,
        bytes,
    };
    let database = tokio::task::spawn_blocking(move || ffi::Database::open(api, &path, source))
        .await
        .map_err(|e| e.to_string())??;
    let state = server::App::new(database);
    let listener = tokio::net::TcpListener::bind(opts.listen)
        .await
        .map_err(|e| e.to_string())?;
    println!(
        "GeoSite Inspector listening on http://{}",
        listener.local_addr().map_err(|e| e.to_string())?
    );
    axum::serve(listener, server::router(state))
        .with_graceful_shutdown(async {
            let _ = tokio::signal::ctrl_c().await;
        })
        .await
        .map_err(|e| e.to_string())
}
