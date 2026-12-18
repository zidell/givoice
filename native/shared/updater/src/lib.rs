//! Only an explicit launch consults the cache. The worker never starts or stops the app.
use sha2::{Digest, Sha256};
use std::{
    env, fs, io,
    path::{Path, PathBuf},
    process::Command,
    thread,
    time::Duration,
};

#[cfg(windows)]
const PLATFORM: &str = "windows";
#[cfg(unix)]
const PLATFORM: &str = "linux";
#[cfg(windows)]
const ASSET: &str = "Givoice-windows-x64.exe";
#[cfg(unix)]
const ASSET: &str = "Givoice-ubuntu-amd64";
#[cfg(windows)]
const EXE: &str = "Givoice.exe";
#[cfg(unix)]
const EXE: &str = "givoice";
const LAUNCHER: &str = "GIVOICE_INSTALLED_LAUNCHER";
const MAX_SIZE: u64 = 64 * 1024 * 1024;
type Version = [u32; 3];

fn version(text: &str) -> Option<Version> {
    let parts: Vec<_> = text
        .split('.')
        .map(str::parse)
        .collect::<Result<_, _>>()
        .ok()?;
    let [a, b, c]: Version = parts.try_into().ok()?;
    (format!("{a}.{b}.{c}") == text).then_some([a, b, c])
}

struct Release<'a> {
    tag: &'a str,
    number: Version,
    size: u64,
    hash: &'a str,
}

impl<'a> Release<'a> {
    fn parse(text: &'a str) -> Option<Self> {
        let mut fields = text.split_ascii_whitespace();
        let tag = fields.next()?;
        let number = version(tag)?;
        let size = fields.next()?.parse().ok()?;
        let hash = fields.next()?;
        if fields.next().is_some()
            || !(1..=MAX_SIZE).contains(&size)
            || hash.len() != 64
            || !hash.bytes().all(|c| c.is_ascii_hexdigit())
        {
            return None;
        }
        Some(Self {
            tag,
            number,
            size,
            hash,
        })
    }

    fn valid(&self, bytes: &[u8]) -> bool {
        bytes.len() as u64 == self.size && format!("{:x}", Sha256::digest(bytes)) == self.hash
    }

    fn ready(&self, root: &Path) -> bool {
        let dir = root.join(self.tag);
        let path = dir.join(EXE);
        fs::read_to_string(dir.join("release")).is_ok_and(|s| s == self.metadata())
            && fs::metadata(&path).is_ok_and(|m| m.is_file() && m.len() == self.size)
            && fs::read(path).is_ok_and(|bytes| self.valid(&bytes))
    }

    fn metadata(&self) -> String {
        format!("{} {} {}", self.tag, self.size, self.hash)
    }
}

fn cache() -> Option<PathBuf> {
    #[cfg(windows)]
    let base = PathBuf::from(env::var_os("LOCALAPPDATA")?);
    #[cfg(unix)]
    let base = env::var_os("XDG_DATA_HOME")
        .map(PathBuf::from)
        .filter(|p| p.is_absolute())
        .or_else(|| Some(PathBuf::from(env::var_os("HOME")?).join(".local/share")))?;
    base.is_absolute()
        .then(|| base.join("givoice/updates").join(PLATFORM))
}

fn releases(root: &Path) -> Vec<(Version, PathBuf)> {
    let mut entries = Vec::new();
    if let Ok(dir) = fs::read_dir(root) {
        for item in dir.flatten() {
            if let Some(v) = item.file_name().to_str().and_then(version) {
                if item.file_type().is_ok_and(|t| t.is_dir()) {
                    entries.push((v, item.path()));
                }
            }
        }
    }
    entries.sort_unstable_by(|a, b| b.0.cmp(&a.0));
    entries
}

fn candidates(root: &Path, current: Version) -> impl Iterator<Item = (String, PathBuf)> + '_ {
    releases(root).into_iter().filter_map(move |(number, dir)| {
        if number <= current {
            return None;
        }
        let text = fs::read_to_string(dir.join("release")).ok()?;
        let release = Release::parse(&text)?;
        (release.number == number && release.ready(root))
            .then(|| (release.tag.to_owned(), dir.join(EXE)))
    })
}

fn stage(root: &Path, release: &Release, bytes: &[u8], installed: &Path) -> io::Result<()> {
    if !release.valid(bytes) {
        return Err(io::Error::other("update digest or size mismatch"));
    }
    fs::create_dir_all(root)?;
    let temp = tempfile::tempdir_in(root)?;
    let path = temp.path().join(EXE);
    fs::write(&path, bytes)?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::{symlink, PermissionsExt};
        fs::set_permissions(&path, fs::Permissions::from_mode(0o700))?;
        // Keep using the private accessibility runtime shipped with the base install.
        let bin = installed.parent().ok_or(io::ErrorKind::InvalidInput)?;
        let libs = if bin.join("atspi").is_dir() {
            bin.join("atspi")
        } else {
            bin.join("../lib/givoice/atspi")
        };
        symlink(libs.canonicalize()?, temp.path().join("atspi"))?;
    }
    #[cfg(windows)]
    let _ = installed;
    fs::write(temp.path().join("release"), release.metadata())?;
    let dest = root.join(release.tag);
    if dest.exists() {
        if release.ready(root) {
            return Ok(());
        }
        let old = tempfile::tempdir_in(root)?;
        fs::rename(&dest, old.path().join("damaged"))?;
    }
    fs::rename(temp.path(), dest)
}

fn check(root: &Path, current: Version) -> Result<(), Box<dyn std::error::Error>> {
    let agent = ureq::Agent::config_builder()
        .https_only(true)
        .timeout_global(Some(Duration::from_secs(120)))
        .build()
        .new_agent();
    download(
        root,
        current,
        &launcher()?,
        &agent,
        &format!("https://zidell.github.io/givoice/{PLATFORM}-update.txt"),
        "https://github.com/zidell/givoice/releases/download",
    )
}

fn download(
    root: &Path,
    current: Version,
    installed: &Path,
    agent: &ureq::Agent,
    feed: &str,
    releases_url: &str,
) -> Result<(), Box<dyn std::error::Error>> {
    let text = agent
        .get(feed)
        .call()?
        .body_mut()
        .with_config()
        .limit(256)
        .read_to_string()?;
    let release = Release::parse(&text).ok_or("invalid update feed")?;
    if release.number > current && !release.ready(root) {
        let url = format!("{releases_url}/{PLATFORM}-v{}/{ASSET}", release.tag);
        let bytes = agent
            .get(url)
            .call()?
            .body_mut()
            .with_config()
            // ureq needs one more byte to observe EOF. stage checks the exact length.
            .limit(release.size + 1)
            .read_to_vec()?;
        stage(root, &release, &bytes, installed)?;
    }
    // Retain one fallback. Never prune the active version or a pending release.
    for (_, path) in releases(root)
        .into_iter()
        .filter(|(v, _)| *v < current)
        .skip(1)
    {
        let _ = fs::remove_dir_all(path);
    }
    Ok(())
}

pub fn launcher() -> io::Result<PathBuf> {
    if let Some(path) = env::var_os(LAUNCHER) {
        return Ok(PathBuf::from(path));
    }
    env::current_exe()
}

pub fn launch_update() -> bool {
    let (Some(current), Some(root)) = (option_env!("GIVOICE_VERSION").and_then(version), cache())
    else {
        return false;
    };
    let Ok(original) = launcher() else {
        return false;
    };
    for (tag, exe) in candidates(&root, current) {
        // Probe in a separate process so a missing runtime cannot take down the launcher.
        if !Command::new(&exe)
            .arg(format!("--update-probe={tag}"))
            .status()
            .is_ok_and(|s| s.success())
        {
            continue;
        }
        let mut cmd = Command::new(exe);
        cmd.args(env::args_os().skip(1))
            .envs([(LAUNCHER, &original)]);
        #[cfg(windows)]
        if cmd.spawn().is_ok() {
            return true;
        }
        #[cfg(unix)]
        {
            use std::os::unix::process::CommandExt;
            let _ = cmd.exec();
        }
    }
    false
}

pub fn start() {
    let (Some(current), Some(root)) = (option_env!("GIVOICE_VERSION").and_then(version), cache())
    else {
        return;
    };
    let _ = thread::Builder::new().name("update".into()).spawn(move || {
        thread::sleep(Duration::from_secs(10));
        loop {
            if check(&root, current).is_err() {
                eprintln!("Givoice update check failed");
            }
            thread::sleep(Duration::from_secs(6 * 60 * 60));
        }
    });
}

#[cfg(unix)]
#[no_mangle]
pub extern "C" fn givoice_launch_update() {
    launch_update();
}
#[cfg(unix)]
#[no_mangle]
pub extern "C" fn givoice_update_start() {
    start();
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reject_invalid_feed() {
        for input in ["", "1.2", "1.2.3 12 xyz", "1.2.3 0", "../5.2.0 1 deadbeef"] {
            assert!(Release::parse(input).is_none());
        }
        for input in ["1.2.3.4", "01.2.3", "1.2.+1", "4294967296.0.0", "../1.2.3"] {
            assert!(version(input).is_none());
        }
    }

    #[test]
    fn offline_launch_prefers_newest_valid_release() {
        let tmp = tempfile::tempdir().unwrap();
        let root = tmp.path();
        fs::create_dir(root.join("atspi")).unwrap();
        let original = root.join(EXE);
        fs::write(&original, b"installed").unwrap();
        let data = b"update";
        let hash = format!("{:x}", Sha256::digest(data));
        for tag in ["0.1.9", "0.1.10"] {
            let metadata = format!("{tag} 6 {hash}");
            let release = Release::parse(&metadata).unwrap();
            assert!(stage(root, &release, b"broken", &original).is_err());
            assert!(stage(root, &release, b"short", &original).is_err());
            assert!(!release.ready(root));
            stage(root, &release, data, &original).unwrap();
            assert!(release.ready(root));
        }
        let first = || candidates(root, [0, 1, 8]).next().unwrap().0;
        assert_eq!(first(), "0.1.10");
        assert!(candidates(root, [0, 1, 10]).next().is_none());
        fs::write(root.join("0.1.10").join(EXE), b"broken").unwrap();
        assert_eq!(first(), "0.1.9");
        fs::remove_file(root.join("0.1.9/release")).unwrap();
        assert!(candidates(root, [0, 1, 8]).next().is_none());
        assert_eq!(fs::read(original).unwrap(), b"installed");
    }

    #[test]
    fn download_once_then_launch_offline() {
        use std::io::{BufRead, BufReader, Write};
        let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let url = format!("http://{}", listener.local_addr().unwrap());
        let data = "new binary";
        let metadata = format!("1.0.1 {} {:x}\n", data.len(), Sha256::digest(data));
        let server = thread::spawn(move || {
            for (path, body) in [
                ("feed", &*metadata),
                (&*format!("{PLATFORM}-v1.0.1/{ASSET}"), data),
                ("feed", &*metadata),
            ] {
                let (mut stream, _) = listener.accept().unwrap();
                let mut lines = BufReader::new(&stream).lines();
                assert_eq!(
                    lines.next().unwrap().unwrap(),
                    format!("GET /{path} HTTP/1.1")
                );
                while !lines.next().unwrap().unwrap().is_empty() {}
                write!(
                    stream,
                    "HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",
                    body.len()
                )
                .unwrap();
            }
        });
        let tmp = tempfile::tempdir().unwrap();
        let root = tmp.path();
        fs::create_dir(root.join("atspi")).unwrap();
        let agent = ureq::Agent::config_builder()
            .proxy(None)
            .timeout_global(Some(Duration::from_secs(5)))
            .build()
            .new_agent();
        for _ in 0..2 {
            download(
                root,
                [1, 0, 0],
                &root.join(EXE),
                &agent,
                &format!("{url}/feed"),
                &url,
            )
            .unwrap();
        }
        server.join().unwrap();
        let (tag, file) = candidates(root, [1, 0, 0]).next().unwrap();
        assert_eq!(tag, "1.0.1");
        assert_eq!(fs::read_to_string(file).unwrap(), data);
    }
}
