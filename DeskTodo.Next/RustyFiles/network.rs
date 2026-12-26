// One interactive worker per open transfer dialog. Stdin closing ends discovery.
use anyhow::{Result, bail, ensure};
use rf_nearby::*;
use serde_json::json;
use std::{
    io::{self, BufRead},
    path::Path,
    sync::Arc,
};
#[allow(dead_code)]
mod ftp;
#[allow(dead_code)]
mod remote;
#[allow(dead_code)]
mod sftp;
#[allow(dead_code)]
mod wide;
mod tr {
    pub fn tr(text: &'static str) -> &'static str {
        text
    }
}
mod listing {
    use rf_core::{Entry, EntryKind};
    use windows::Win32::Storage::FileSystem::WIN32_FIND_DATAW;
    pub fn to_entry(data: &WIN32_FIND_DATAW) -> Option<Entry> {
        let name = crate::wide::from_wide(&data.cFileName);
        if !crate::sftp::local_name_ok(&name) {
            return None;
        }
        let kind = if data.dwFileAttributes & 16 != 0 {
            EntryKind::Dir
        } else {
            EntryKind::File
        };
        let size = (u64::from(data.nFileSizeHigh) << 32) | u64::from(data.nFileSizeLow);
        Some(Entry::new(&name, kind, size, 0, 0, data.dwFileAttributes))
    }
}

fn emit(value: serde_json::Value) {
    use std::io::Write;
    let _ = writeln!(io::stdout().lock(), "{value}");
}
struct Listener;
impl NearbyListener for Listener {
    fn peers_changed(&self, peers: Vec<Peer>) {
        emit(json!([
            "peers",
            peers
                .into_iter()
                .map(|p| json!([p.id, p.name, p.trusted]))
                .collect::<Vec<_>>()
        ]));
    }
    fn offer(&self, o: Offer) {
        emit(json!([
            "offer",
            o.id,
            o.from_name,
            o.file_count,
            o.total_bytes,
            o.names.first(),
            o.transfer
        ]));
    }
    fn receiving(&self, o: Offer) {
        self.offer(o);
    }
    fn progress(&self, t: u64, done: u64, total: u64) {
        emit(json!(["progress", t, done, total]));
    }
    fn finished(&self, t: u64, r: TransferResult) {
        emit(json!(["finished", t, r.ok, r.error]));
    }
    fn pairing_code(&self, peer: String, code: String) {
        emit(json!(["code", peer, code]));
    }
    fn paired(&self, peer: String, ok: bool) {
        emit(json!(["paired", peer, ok]));
    }
    fn visibility_changed(&self, _: Visibility) {
        emit(json!(["private"]));
    }
    fn speed_measured(&self, _: String, r: SpeedResult) {
        emit(json!(["speed", r.ok, r.up_bps, r.down_bps, r.error]));
    }
    fn status(&self, status: NetStatus) {
        if let NetStatus::DiscoveryUnavailable { reason } = status {
            emit(json!(["error", reason]));
        }
    }
}

fn ferry(a: &[String], hub: &mut Option<Arc<Nearby>>) -> Result<()> {
    if a[0] == "start" && a.len() == 4 {
        ensure!(hub.is_none(), "已启动");
        let test = a[3] == "loopback";
        let service = Nearby::start(
            Config {
                name: std::env::var("COMPUTERNAME").unwrap_or_else(|_| "DeskTodo".into()),
                os: "windows".into(),
                state_dir: a[1].clone(),
                inbox: a[2].clone(),
                auto_accept_trusted: false,
                port: 0,
                discovery: !test,
                everyone_minutes: 5,
                local_only: test,
            },
            Arc::new(Listener),
        )?;
        service.set_visibility(if test {
            Visibility::Everyone
        } else {
            Visibility::Trusted
        });
        emit(json!(["ready", service.port(), service.id()]));
        *hub = Some(service);
        return Ok(());
    }
    let f = hub
        .as_ref()
        .ok_or_else(|| anyhow::anyhow!("服务尚未启动"))?;
    let arg = a.get(1).cloned().unwrap_or_default();
    match a[0].as_str() {
        "refresh" => {
            f.refresh();
            Listener.peers_changed(f.peers());
        }
        "visibility" => f.set_visibility(if arg == "open" {
            Visibility::Everyone
        } else {
            Visibility::Trusted
        }),
        "send" if a.len() > 2 => {
            emit(json!(["sending", f.send(arg, a[2..].to_vec())?]));
        }
        "address" if a.len() > 2 => {
            emit(json!(["sending", f.send_to_address(arg, a[2..].to_vec())?]));
        }
        "accept" if a.len() == 3 => f.accept(arg.parse()?, a[2].clone()),
        "reject" => f.reject(arg.parse()?),
        "pair" => f.pair(arg)?,
        "confirm" if a.len() == 3 => f.confirm_pairing(arg, a[2] == "yes"),
        "forget" => f.forget(arg)?,
        "speed" => {
            f.measure_speed(arg)?;
        }
        "cancel" => f.cancel(arg.parse()?),
        _ => bail!("不支持的传输操作"),
    }
    Ok(())
}

fn server(a: &[String]) -> Result<()> {
    ensure!(a.len() >= 3, "缺少地址");
    let mut url = a[1].clone();
    ensure!(!url.chars().any(char::is_control), "地址无效");
    if let Some(u) = sftp::SftpUrl::parse(&url) {
        if !a[2].is_empty() {
            sftp::set_password(&u.target(), a[2].clone());
        }
    } else {
        let u = ftp::FtpUrl::parse(&url).ok_or_else(|| anyhow::anyhow!("只支持 FTP 或 SFTP"))?;
        if !a[2].is_empty() {
            ensure!(
                !a[2].contains(['/', '@', '\\']) && !a[2].chars().any(char::is_control),
                "FTP 密码含有不支持的字符"
            );
            let user = u.user.unwrap_or("anonymous".into());
            url = format!("ftp://{user}:{}@{}:{}{}", a[2], u.host, u.port, u.path);
        }
    }
    match a[0].as_str() {
        "list" => {
            let rows = remote::list(&url)?;
            emit(json!([
                "entries",
                rows.into_iter()
                    .filter(
                        |r| !r.name.contains(['/', '\\']) && !r.name.chars().any(char::is_control)
                    )
                    .map(|r| json!([r.name.as_ref(), r.is_dir(), r.size]))
                    .collect::<Vec<_>>()
            ]));
        }
        "get" if a.len() == 5 => {
            ensure!(sftp::local_name_ok(&a[3]), "无效文件名");
            let dest = Path::new(&a[4]);
            ensure!(dest.is_absolute() && dest.is_dir(), "本地目录不可用");
            // Isolate partial transfers. Publish without replacing a local file.
            let folder = dest.join(format!(
                ".desk-transfer-{}-{}",
                std::process::id(),
                std::time::SystemTime::now()
                    .duration_since(std::time::UNIX_EPOCH)?
                    .as_nanos()
            ));
            std::fs::create_dir(&folder)?;
            let temp = folder.join("incomplete");
            let result = (|| -> Result<()> {
                remote::download(&ftp::child_url(&url, &a[3]), &temp)?;
                let mut mark = temp.as_os_str().to_os_string();
                mark.push(":Zone.Identifier");
                std::fs::write(mark, b"[ZoneTransfer]\r\nZoneId=3\r\n")?;
                let target = dest.join(&a[3]);
                std::fs::hard_link(&temp, &target)?;
                Ok(())
            })();
            let _ = std::fs::remove_file(&temp);
            let _ = std::fs::remove_dir(&folder);
            result?;
            emit(json!(["done"]));
        }
        "put" if a.len() == 4 => {
            let local = Path::new(&a[3]);
            ensure!(local.is_absolute() && local.is_file(), "请选择单个文件");
            let name = local.file_name().unwrap().to_string_lossy();
            ensure!(
                !remote::list(&url)?
                    .iter()
                    .any(|r| remote::same_name(&url, &r.name, &name)),
                "服务器上已有同名项目"
            );
            remote::upload(local, &url)?;
            emit(json!(["done"]));
        }
        "mkdir" if a.len() == 4 => {
            ensure!(sftp::local_name_ok(&a[3]), "名称无效");
            remote::make_dir(&url, &a[3])?;
            emit(json!(["done"]));
        }
        _ => bail!("远端操作无效"),
    }
    Ok(())
}

fn main() {
    let mut hub = None;
    for line in io::stdin().lock().lines().map_while(Result::ok) {
        let Ok(a) = serde_json::from_str::<Vec<String>>(&line) else {
            break;
        };
        let Some(mode) = a.first() else { break };
        let result = match mode.as_str() {
            "list" | "put" | "get" | "mkdir" => server(&a),
            "trust" if a.len() == 3 => sftp::trust(&a[1], &a[2])
                .map(|_| emit(json!(["done"])))
                .map_err(Into::into),
            _ => ferry(&a, &mut hub),
        };
        if let Err(e) = result {
            if let Some(sftp::Question::UnknownKey {
                target,
                algorithm,
                fingerprint,
            }) = sftp::Question::decode(&e.to_string())
            {
                emit(json!(["key", target, algorithm, fingerprint]));
            } else if sftp::Question::decode(&e.to_string()).is_some() {
                emit(json!(["error", "服务器需要密码，或拒绝了当前凭据。"]));
            } else if mode == "list" || mode == "put" || mode == "get" || mode == "mkdir" {
                let message = e.to_string();
                let safe = if a
                    .get(2)
                    .is_some_and(|pw| !pw.is_empty() && message.contains(pw))
                {
                    "连接或传输失败"
                } else {
                    &message
                };
                emit(json!(["error", safe]));
            } else {
                emit(json!(["error", e.to_string()]));
            }
        }
    }
    if let Some(service) = hub {
        service.stop();
    }
}
