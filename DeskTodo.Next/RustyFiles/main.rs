// WinUI starts one worker per operation. A JSON array on stdin keeps long paths
// and large selections out of command lines. One JSON value per stdout line.
use anyhow::{Context, Result, bail, ensure};
use serde_json::json;
use std::collections::HashSet;
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::sync::{
    Arc,
    atomic::{AtomicBool, Ordering},
};

#[allow(dead_code, unused_imports)]
mod drives;
#[allow(dead_code, unused_imports)]
mod fastcopy;
#[allow(dead_code, unused_imports)]
mod fileops;
#[allow(dead_code, unused_imports)]
mod journal;
#[allow(dead_code, unused_imports)]
mod localized;
#[allow(dead_code, unused_imports)]
mod mft;
#[allow(dead_code, unused_imports)]
mod nameindex;
#[allow(dead_code, unused_imports)]
mod search;
#[allow(dead_code, unused_imports)]
mod usn;
#[allow(dead_code, unused_imports)]
mod wide;

#[derive(Default, serde::Deserialize)]
#[serde(default, deny_unknown_fields)]
struct Settings {
    password: Option<String>,
    level: Option<u32>,
    volume: Option<u64>,
    verify: u8,
    limit: u64,
}
fn format(name: &str) -> Result<rf_archive::Format> {
    use rf_archive::Format::*;
    Ok(match name {
        "7z" => SevenZ,
        "zip" => Zip,
        "tar" => Tar,
        "tar.gz" => TarGz,
        "tar.zst" => TarZst,
        _ => bail!("不支持此压缩格式"),
    })
}
fn list(path: &Path, prefix: &str, cancel: &AtomicBool, opts: &rf_archive::Options) -> Result<()> {
    let mut out = io::BufWriter::new(io::stdout().lock());
    let mut dirs = HashSet::new();
    let mut files = HashSet::new();
    let mut found = prefix.is_empty();
    for entry in rf_archive::list_with(path, opts)? {
        ensure!(!cancel.load(Ordering::Relaxed), "已取消");
        let mut key = entry.path;
        if key.contains('\\') {
            key = key.replace('\\', "/");
        }
        // Some 7z directories don't include the trailing separator.
        if entry.is_dir && prefix.strip_suffix('/') == Some(key.as_str()) {
            found = true;
            continue;
        }
        let Some(tail) = key.strip_prefix(prefix) else {
            continue;
        };
        found = true;
        let name = tail.split('/').next().unwrap_or("");
        if matches!(name, "" | "." | "..") || name.chars().any(char::is_control) {
            continue;
        }
        let folder = entry.is_dir || tail.contains('/');
        if folder && dirs.contains(name) {
            continue;
        }
        ensure!(
            if folder {
                !files.contains(name) && dirs.insert(name.to_string())
            } else {
                !dirs.contains(name) && files.insert(name.to_string())
            },
            "压缩包内有同名项目，无法安全区分"
        );
        writeln!(
            out,
            "{}",
            json!([
                name,
                folder,
                if folder { 0 } else { entry.size },
                entry.modified_ms
            ])
        )?;
    }
    ensure!(found, "压缩包内的目录已不存在");
    out.flush()?;
    Ok(())
}

fn search(
    root: &Path,
    cache: &Path,
    query: &str,
    rebuild: bool,
    cancel: &AtomicBool,
) -> Result<()> {
    use nameindex::Index;
    ensure!(
        root.is_dir() && !query.trim().is_empty(),
        "目录不可用或没有输入搜索词"
    );
    std::fs::create_dir_all(cache)?;
    let file = cache.join("names.rfidx");
    let mut loaded = if rebuild {
        None
    } else {
        Index::load(&file).ok().filter(|i| i.root() == root)
    };
    let mut changed = true;
    let mut phase = "build";
    if let Some(ix) = loaded.as_mut() {
        match ix.catch_up(cancel) {
            Ok(n) => {
                changed = n > 0;
                phase = "journal";
            }
            // A volume with no USN journal uses a short-lived snapshot.
            Err(_)
                if ix.journal().is_none()
                    && file
                        .metadata()?
                        .modified()?
                        .elapsed()
                        .is_ok_and(|t| t.as_secs() < 900) =>
            {
                changed = false;
                phase = "snapshot";
            }
            Err(_) => loaded = None,
        }
    }
    ensure!(!cancel.load(Ordering::Relaxed), "已取消");
    let ix = loaded.unwrap_or_else(|| Index::build(root, cancel));
    ensure!(!cancel.load(Ordering::Relaxed), "已取消");
    if changed || !ix.save_position(&file).unwrap_or(false) {
        ix.save(&file)?;
    }
    let hits = ix.search(query, None, false, 200).unwrap_or_default();
    println!("{}", json!([phase, ix.live(), ix.memory(), hits]));
    Ok(())
}

fn copy(
    sources: &[PathBuf],
    dest: &Path,
    cancel: Arc<AtomicBool>,
    paused: Arc<AtomicBool>,
    settings: &Settings,
) -> Result<()> {
    fileops::refuse_into_own_folder(sources, dest)?;
    let dir = dest.canonicalize()?;
    for path in sources {
        ensure!(
            path.parent().context("不能复制卷根目录")?.canonicalize()? != dir,
            "源与目标目录相同"
        );
        ensure!(path.exists(), "源文件已不存在");
    }
    let mut tracker = fileops::Tracker::new(
        Box::new(|total, done, _| {
            if total > 0 {
                println!("{}", json!([done, total]));
            }
        }),
        cancel,
    );
    tracker.paused = paused;
    tracker.limit.store(settings.limit, Ordering::Relaxed);
    tracker.set_verify(match settings.verify {
        1 => fastcopy::Verify::Quick,
        2 => fastcopy::Verify::Full,
        _ => fastcopy::Verify::Off,
    });
    tracker.no_room = Some(Box::new(|_, _, _| fileops::NoRoom::Cancel));
    let out = fastcopy::copy(sources, dest, &tracker, fastcopy::workers(sources, dest));
    ensure!(
        !fastcopy::stopped(&out),
        "复制已取消或目标空间不足，已完成的文件保留"
    );
    ensure!(
        out.failed.is_empty() && out.whole.is_empty(),
        "{} 项无法复制（链接、权限或文件占用），已完成的文件保留。",
        out.failed.len() + out.whole.len()
    );
    let bad = fastcopy::verify(&out, &tracker);
    ensure!(bad == 0, "复制后校验失败，共 {bad} 项，源文件未修改。");
    Ok(())
}

fn run() -> Result<()> {
    let mut request = String::new();
    io::stdin().read_line(&mut request)?;
    let mut args: Vec<String> = serde_json::from_str(&request)?;
    // Optional first field contains task settings. It stays off the command line.
    let settings = if args.first().is_some_and(|s| s.starts_with('{')) {
        serde_json::from_str::<Settings>(&args.remove(0))
            .map_err(|_| anyhow::anyhow!("任务设置无效"))?
    } else {
        Settings::default()
    };
    drop(request);
    let mut opts = rf_archive::Options {
        password: settings.password.clone(),
        ..Default::default()
    };
    ensure!(args.len() >= 2, "请求格式无效");
    let cancel = Arc::new(AtomicBool::new(false));
    let stop = cancel.clone();
    let paused = Arc::new(AtomicBool::new(false));
    let pause = paused.clone();
    std::thread::spawn(move || {
        // The host closes stdin on cancellation or exit. Standalone tests
        // can send an explicit empty second line to indicate no controller.
        let mut line = String::new();
        loop {
            line.clear();
            if io::stdin().read_line(&mut line).unwrap_or(0) == 0 || line.trim() == "cancel" {
                stop.store(true, Ordering::Relaxed);
                break;
            }
            match line.trim() {
                "pause" => pause.store(true, Ordering::Relaxed),
                "resume" => pause.store(false, Ordering::Relaxed),
                _ => break,
            }
        }
    });
    let path = Path::new(&args[1]);
    ensure!(path.is_absolute(), "需要绝对路径");
    let cancelled = || cancel.load(Ordering::Relaxed);
    let mut last = None;
    let mut progress = |p: rf_archive::Progress| {
        let percent = p
            .done_bytes
            .saturating_mul(100)
            .checked_div(p.total_bytes)
            .unwrap_or(0);
        if last != Some(percent) {
            println!("{}", json!([percent, 100]));
            last = Some(percent);
        }
    };
    match args[0].as_str() {
        "list" if args.len() == 3 => list(path, &args[2], &cancel, &opts)?,
        "search" | "rebuild" if args.len() == 4 => {
            let cache = Path::new(&args[2]);
            ensure!(cache.is_absolute(), "缓存目录无效");
            search(path, cache, &args[3], args[0] == "rebuild", &cancel)?;
        }
        "add" | "mkdir" | "rename" | "remove" if args.len() >= 3 => {
            ensure!(
                rf_archive::is_editable(path) && path.is_file(),
                "无法编辑此压缩包"
            );
            if rf_archive::needs_password(path)? {
                rf_archive::check_password(path, &opts)?;
            }
            match args[0].as_str() {
                "add" if args.len() > 3 => {
                    let files: Vec<_> = args[3..].iter().map(PathBuf::from).collect();
                    ensure!(
                        files.iter().all(|p| p.is_absolute() && p.exists()),
                        "来源无效"
                    );
                    rf_archive::add(path, &files, &args[2], &opts, &mut progress, &cancelled)?;
                }
                "mkdir" if args.len() == 4 => {
                    rf_archive::create_dir(
                        path,
                        &args[2],
                        &args[3],
                        &opts,
                        &mut progress,
                        &cancelled,
                    )?;
                }
                "rename" if args.len() == 4 => {
                    rf_archive::rename(path, &args[2], &args[3], &opts, &mut progress, &cancelled)?;
                }
                "remove" => {
                    rf_archive::delete(path, &args[2..], &opts, &mut progress, &cancelled)?;
                }
                _ => bail!("参数无效"),
            }
        }
        "convert" if args.len() == 3 => {
            rf_archive::convert(
                path,
                format(&args[2])?,
                settings.level.unwrap_or(4),
                &mut progress,
                &cancelled,
            )?;
        }
        "copy" | "zip" | "7z" | "tar" | "tar.gz" | "tar.zst" if args.len() > 2 => {
            let sources: Vec<PathBuf> = args[2..].iter().map(PathBuf::from).collect();
            ensure!(sources.iter().all(|s| s.is_absolute()), "源路径无效");
            if args[0] == "copy" {
                ensure!(path.is_dir(), "目标目录不可用");
                copy(&sources, path, cancel.clone(), paused, &settings)?;
            } else {
                fileops::refuse_into_own_folder(&sources, path)?;
                let fmt = format(&args[0])?;
                let config = rf_archive::CompressOptions {
                    password: settings.password,
                    volume_size: settings.volume,
                    ..Default::default()
                };
                rf_archive::compress_with(
                    &sources,
                    path,
                    fmt,
                    settings.level.unwrap_or(4),
                    &config,
                    &mut progress,
                    &cancelled,
                )?;
            }
        }
        "extract" if args.len() >= 3 => {
            let dest = Path::new(&args[2]);
            ensure!(dest.is_absolute(), "目标目录无效");
            if rf_archive::needs_password(path)? {
                rf_archive::check_password(path, &opts)?;
            }
            // A fresh directory prevents merging into preexisting junctions.
            std::fs::create_dir(dest).context("无法创建解压目录，请使用尚不存在的名称")?;
            opts.only = args[3..].to_vec();
            let result = rf_archive::extract_with(path, dest, &opts, &mut progress, &cancelled)?;
            ensure!(
                opts.only.is_empty() || result.files + result.dirs + result.skipped > 0,
                "未找到所选项目，请刷新压缩包"
            );
            ensure!(
                result.skipped == 0,
                "已跳过 {} 个链接或不支持的项目",
                result.skipped
            );
        }
        _ => bail!("未知文件操作"),
    }
    Ok(())
}

fn main() {
    if let Err(error) = run() {
        if error.downcast_ref::<rf_archive::PasswordError>().is_some() {
            eprintln!("压缩包需要密码或密码不正确。");
            std::process::exit(3);
        }
        eprintln!("{error:#}");
        std::process::exit(1);
    }
}
