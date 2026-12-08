//! `eclipse-sandbox`: runs a Java (Minecraft) command inside the OS sandbox
//! provided by the vendored `modrinth-sandbox` crate (bubblewrap on Linux,
//! AppContainer on Windows, Seatbelt on macOS).
//!
//! The launcher calls this program instead of running `java` directly. Standard
//! input, output and error are inherited, and the child's exit code is
//! propagated (signals become 128 + n on Unix).

#[cfg(unix)]
use std::io::Read;
use std::{
    ffi::{OsStr, OsString},
    path::{Path, PathBuf},
};

use anyhow::{Context, Result, anyhow, bail};
use modrinth_sandbox::{
    PathRule, SandboxArg, SandboxCommand, SandboxEnv, SandboxStdio,
    minecraft::{MinecraftCommand, setup_minecraft_command},
};

const USAGE: &str = "\
usage:
  eclipse-sandbox --check
  eclipse-sandbox [options] --home DIR -- <executable> [args...]

options:
  --check            exit 0 and print `ok` if the sandbox works on this machine,
                     otherwise print the reason and exit 1
  --home DIR         persistent directory for the sandboxed HOME, XDG dirs and
                     -Duser.home (created if missing; read-write)
  --instance DIR     instance (.minecraft) directory, read-write; also the default
                     working directory (defaults to --home)
  --read PATH        extra path the game can read (repeatable)
  --write PATH       extra path the game can read and write (repeatable)
  --deny PATH        path the game must never see, even inside a granted path
                     (repeatable)
  --natives DIR      extracted natives directory (read-only)
  --assets DIR       assets directory (read-only; assets/skins is read-write)
  --cwd DIR          working directory inside the sandbox
  --no-network       no network access
  --env NAME         pass this host environment variable through (repeatable)
  --env NAME=VALUE   set an environment variable in the sandbox (repeatable)
  -h, --help         show this help
  -V, --version      show the version

Environment variables passed through by default: the sandbox crate's list
(display, audio, GPU, locale) and every INST_* variable.
Set ECLIPSE_SANDBOX_LOG (e.g. `debug`) to change the log level (default `warn`).";

/// Exit code for errors of eclipse-sandbox itself (like `docker run`).
const EXIT_SANDBOX_ERROR: i32 = 125;
const EXIT_USAGE: i32 = 2;

#[derive(Default, Debug)]
struct Options {
    check: bool,
    home: Option<PathBuf>,
    instance: Option<PathBuf>,
    read: Vec<PathBuf>,
    write: Vec<PathBuf>,
    deny: Vec<PathBuf>,
    natives: Option<PathBuf>,
    assets: Option<PathBuf>,
    cwd: Option<PathBuf>,
    no_network: bool,
    env: Vec<OsString>,
    command: Vec<OsString>,
}

fn main() {
    // On Windows the sandbox may relaunch this executable (elevated) with
    // `--modrinth-sandbox-helper` to set up ACLs; handle that before anything else.
    match modrinth_sandbox::helper::run_default() {
        Ok(true) => std::process::exit(0),
        Ok(false) => {}
        Err(err) => {
            eprintln!("eclipse-sandbox: helper failed: {err:#}");
            std::process::exit(1);
        }
    }

    let options = match parse_args(std::env::args_os().skip(1)) {
        Ok(Some(options)) => options,
        Ok(None) => std::process::exit(0),
        Err(err) => {
            eprintln!("eclipse-sandbox: {err}\n\n{USAGE}");
            std::process::exit(EXIT_USAGE);
        }
    };

    init_logging();

    let runtime = match tokio::runtime::Builder::new_current_thread()
        .enable_all()
        .build()
    {
        Ok(runtime) => runtime,
        Err(err) => {
            eprintln!("eclipse-sandbox: creating async runtime: {err}");
            std::process::exit(EXIT_SANDBOX_ERROR);
        }
    };

    let code = runtime.block_on(async {
        if options.check {
            match check().await {
                Ok(()) => {
                    println!("ok");
                    0
                }
                Err(reason) => {
                    println!("{reason}");
                    1
                }
            }
        } else {
            match run(options).await {
                Ok(code) => code,
                Err(err) => {
                    eprintln!("eclipse-sandbox: {err:#}");
                    EXIT_SANDBOX_ERROR
                }
            }
        }
    });
    drop(runtime);
    std::process::exit(code);
}

fn init_logging() {
    let filter = tracing_subscriber::EnvFilter::try_from_env("ECLIPSE_SANDBOX_LOG")
        .unwrap_or_else(|_| tracing_subscriber::EnvFilter::new("warn"));
    tracing_subscriber::fmt()
        .with_env_filter(filter)
        .with_writer(std::io::stderr)
        .with_target(false)
        .without_time()
        .with_ansi(false)
        .init();
}

/// Returns `Ok(None)` if the program should exit successfully (help/version).
fn parse_args(
    args: impl IntoIterator<Item = OsString>,
) -> Result<Option<Options>, String> {
    let mut options = Options::default();
    let mut args = args.into_iter();

    while let Some(arg) = args.next() {
        if arg == "--" {
            options.command.extend(args.by_ref());
            break;
        }
        let Some(arg_str) = arg.to_str() else {
            return Err(format!("unexpected argument {arg:?}"));
        };
        // Split `--flag=value`
        let (flag, inline_value) = match arg_str.split_once('=') {
            Some((flag, value)) if flag.starts_with("--") => {
                (flag, Some(OsString::from(value)))
            }
            _ => (arg_str, None),
        };
        let mut value = || -> Result<OsString, String> {
            if let Some(value) = inline_value.clone() {
                return Ok(value);
            }
            args.next().ok_or_else(|| format!("{flag} needs a value"))
        };

        match flag {
            "-h" | "--help" => {
                println!("{USAGE}");
                return Ok(None);
            }
            "-V" | "--version" => {
                println!("eclipse-sandbox {}", env!("CARGO_PKG_VERSION"));
                return Ok(None);
            }
            "--check" => options.check = true,
            "--no-network" => options.no_network = true,
            "--home" => options.home = Some(value()?.into()),
            "--instance" => options.instance = Some(value()?.into()),
            "--read" => options.read.push(value()?.into()),
            "--write" => options.write.push(value()?.into()),
            "--deny" => options.deny.push(value()?.into()),
            "--natives" => options.natives = Some(value()?.into()),
            "--assets" => options.assets = Some(value()?.into()),
            "--cwd" => options.cwd = Some(value()?.into()),
            "--env" => options.env.push(value()?),
            _ => return Err(format!("unknown option {arg_str:?}")),
        }
    }

    if !options.check {
        if options.command.is_empty() {
            return Err("missing `-- <executable> [args...]`".into());
        }
        if options.home.is_none() {
            return Err("--home is required".into());
        }
    }
    Ok(Some(options))
}

/// Checks that a sandboxed process can actually be started.
async fn check() -> Result<(), String> {
    let env = SandboxEnv::new().await.map_err(describe_env_error)?;

    #[cfg(unix)]
    {
        let executable = ["/bin/true", "/usr/bin/true"]
            .into_iter()
            .map(PathBuf::from)
            .find(|path| path.exists())
            .or_else(|| find_in_path(OsStr::new("true")))
            .ok_or("cannot find `true` to test the sandbox")?;

        let mut command = SandboxCommand::default();
        command.executable = executable;
        command.die_with_parent = true;
        command.stdin = SandboxStdio::Null;
        command.stdout = SandboxStdio::Null;
        command.stderr = SandboxStdio::Pipe;

        let mut child = env
            .spawn(command)
            .await
            .map_err(|err| one_line(&format!("cannot start the sandbox: {err:#}")))?;
        let stderr = child.stderr.take();
        let status = child
            .wait()
            .await
            .map_err(|err| one_line(&format!("cannot wait for the sandbox: {err:#}")))?;
        if !status.success() {
            let mut output = String::new();
            if let Some(mut stderr) = stderr {
                _ = stderr.read_to_string(&mut output);
            }
            let detail = output
                .lines()
                .map(str::trim)
                .find(|line| !line.is_empty())
                .unwrap_or("no error output");
            return Err(one_line(&format!(
                "the sandbox failed to start a test process ({status}): {detail}"
            )));
        }
    }
    #[cfg(not(unix))]
    {
        // Spawning a test process on Windows would create the AppContainer and may
        // ask for elevation, so only the environment is checked here.
        drop(env);
    }

    Ok(())
}

fn describe_env_error(err: anyhow::Error) -> String {
    let message = format!("{err:#}");
    if message.contains("`bwrap`") {
        "bubblewrap (bwrap) is not installed".into()
    } else if message.contains("`xdg-dbus-proxy`") {
        "xdg-dbus-proxy is not installed".into()
    } else {
        one_line(&format!("the sandbox is not available: {message}"))
    }
}

fn one_line(message: &str) -> String {
    message.split_whitespace().collect::<Vec<_>>().join(" ")
}

async fn run(options: Options) -> Result<i32> {
    let (executable, user_args) = options
        .command
        .split_first()
        .context("missing executable")?;

    let executable = resolve_executable(executable)?;
    let is_jvm = is_java(&executable);
    let program_dir = executable
        .parent()
        .context("executable has no parent directory")?
        .to_path_buf();
    // <jre>/bin/java -> <jre>
    let jre_path = if is_jvm
        && program_dir
            .file_name()
            .is_some_and(|name| name.eq_ignore_ascii_case("bin"))
    {
        program_dir.parent().unwrap_or(&program_dir).to_path_buf()
    } else {
        program_dir
    };

    let home = options.home.context("--home is required")?;
    std::fs::create_dir_all(&home)
        .with_context(|| format!("creating home directory {}", home.display()))?;
    let home = canonicalize(&home)?;

    let instance = match &options.instance {
        Some(instance) => canonicalize(instance)
            .with_context(|| format!("instance directory {}", instance.display()))?,
        None => home.clone(),
    };

    let mut minecraft = MinecraftCommand::default();
    minecraft.jre_path = jre_path.clone();
    minecraft.instance_path = instance;
    minecraft.persistent_dir = Some(home);
    if let Some(natives) = &options.natives {
        // Newer versions extract their natives elsewhere, and the launcher never makes this folder
        std::fs::create_dir_all(natives)
            .with_context(|| format!("creating natives directory {}", natives.display()))?;
        minecraft.natives_path = canonicalize(natives)?;
    }
    if let Some(assets) = &options.assets {
        minecraft.assets_path = canonicalize(assets)?;
    }
    minecraft.allow_network = !options.no_network;
    minecraft.stdin = SandboxStdio::Inherit;
    minecraft.stdout = SandboxStdio::Inherit;
    minecraft.stderr = SandboxStdio::Inherit;

    let mut read_paths = options.read.clone();
    if is_jvm {
        read_paths.extend(paths_from_java_args(user_args));
    }
    minecraft.read_only_paths = read_paths
        .iter()
        .filter_map(|path| existing_path(path))
        .collect();
    minecraft.read_write_paths = options
        .write
        .iter()
        .map(|path| absolute(path))
        .collect::<Result<_>>()?;
    minecraft.path_rules = options
        .deny
        .iter()
        .map(|path| Ok(PathRule::HardBlock(absolute(path)?)))
        .collect::<Result<_>>()?;

    minecraft.extra_environment.insert("INSIDE_ECLIPSE_SANDBOX".into(), "1".into());
    let mut passthrough: Vec<SandboxArg> = Vec::new();
    for entry in &options.env {
        let bytes = entry.as_encoded_bytes();
        if let Some(eq) = bytes.iter().position(|&b| b == b'=') {
            // SAFETY: splitting at an ASCII `=` keeps both halves valid.
            let (name, value) = unsafe {
                (
                    OsStr::from_encoded_bytes_unchecked(&bytes[..eq]),
                    OsStr::from_encoded_bytes_unchecked(&bytes[eq + 1..]),
                )
            };
            minecraft
                .extra_environment
                .insert(name.to_os_string().into(), value.to_os_string().into());
        } else {
            passthrough.push(entry.clone().into());
        }
    }
    for (name, _) in std::env::vars_os() {
        if name.as_encoded_bytes().starts_with(b"INST_") {
            passthrough.push(name.into());
        }
    }

    let natives_given = options.natives.is_some();
    let mut command: SandboxCommand = setup_minecraft_command(minecraft)
        .await
        .context("setting up the sandbox command")?;

    // setup_minecraft_command builds a full `java ... -cp <classpath> <main class>`
    // command. The launcher already provides the complete command line, so keep
    // only the JVM options that the crate generates for the sandbox (user.home,
    // temp dirs for JNA/LWJGL/Netty, java.library.path) and put them before the
    // launcher's arguments, so the launcher's own options still win.
    let generated_jvm_args: Vec<SandboxArg> = command
        .args
        .iter()
        .take_while(|arg| arg.as_os_str() != "-cp")
        .filter(|arg| {
            natives_given
                || !arg
                    .as_os_str()
                    .as_encoded_bytes()
                    .starts_with(b"-Djava.library.path=")
        })
        .cloned()
        .collect();
    command.args = if is_jvm { generated_jvm_args } else { Vec::new() };
    command.args.extend(user_args.iter().cloned().map(SandboxArg::from));
    command.executable = executable;
    command.is_jvm = is_jvm;
    command.die_with_parent = true;
    command.stdin = SandboxStdio::Inherit;
    command.stdout = SandboxStdio::Inherit;
    command.stderr = SandboxStdio::Inherit;
    if !is_jvm {
        command.extra_environment.remove(&SandboxArg::from("JAVA_HOME"));
    }
    if let Some(cwd) = &options.cwd {
        command.working_directory = Some(canonicalize(cwd)?);
    }
    command.passthrough_environment.extend(passthrough);

    // Without --natives/--assets the crate's paths are empty, which would turn
    // into relative paths (like `skins`) here; drop them.
    let keep = |path: &PathBuf| path.is_absolute();
    command.read_only_paths.retain(keep);
    command.read_write_paths.retain(keep);
    command.ensure_dirs_exist.retain(keep);

    #[cfg(unix)]
    let mut signals = UnixSignals::new()?;

    let env = SandboxEnv::new()
        .await
        .map_err(|err| anyhow!(describe_env_error(err)))?;
    let mut child = env.spawn(command).await.context("starting the sandbox")?;

    #[cfg(unix)]
    let status = tokio::select! {
        status = child.wait() => status?,
        signal = signals.recv() => {
            _ = child.kill().await;
            _ = child.wait().await;
            drop(child);
            return Ok(128 + signal);
        }
    };
    #[cfg(not(unix))]
    let status = child.wait().await?;
    drop(child);

    #[cfg(unix)]
    if let Some(signal) = status.signal() {
        return Ok(128 + signal);
    }
    Ok(status.code().unwrap_or(1))
}

#[cfg(unix)]
struct UnixSignals {
    term: tokio::signal::unix::Signal,
    int: tokio::signal::unix::Signal,
    hup: tokio::signal::unix::Signal,
}

#[cfg(unix)]
impl UnixSignals {
    fn new() -> Result<Self> {
        use tokio::signal::unix::{SignalKind, signal};
        Ok(Self {
            term: signal(SignalKind::terminate())?,
            int: signal(SignalKind::interrupt())?,
            hup: signal(SignalKind::hangup())?,
        })
    }

    /// Waits for SIGTERM, SIGINT or SIGHUP and returns its number.
    async fn recv(&mut self) -> i32 {
        tokio::select! {
            _ = self.term.recv() => 15,
            _ = self.int.recv() => 2,
            _ = self.hup.recv() => 1,
        }
    }
}

fn is_java(executable: &Path) -> bool {
    executable
        .file_stem()
        .and_then(OsStr::to_str)
        .is_some_and(|stem| {
            stem.eq_ignore_ascii_case("java") || stem.eq_ignore_ascii_case("javaw")
        })
}

/// Paths that the JVM itself needs from the command line: classpath entries,
/// `java.library.path`, `-javaagent` and `-jar`.
fn paths_from_java_args(args: &[OsString]) -> Vec<PathBuf> {
    let mut paths = Vec::new();
    let mut iter = args.iter();
    while let Some(arg) = iter.next() {
        let Some(arg) = arg.to_str() else { continue };
        if matches!(arg, "-cp" | "-classpath" | "--class-path") {
            if let Some(value) = iter.next() {
                paths.extend(std::env::split_paths(value));
            }
        } else if let Some(value) = arg.strip_prefix("--class-path=") {
            paths.extend(std::env::split_paths(value));
        } else if let Some(value) = arg.strip_prefix("-Djava.library.path=") {
            paths.extend(std::env::split_paths(value));
        } else if let Some(value) = arg.strip_prefix("-javaagent:") {
            let jar = value.split_once('=').map_or(value, |(jar, _)| jar);
            paths.push(jar.into());
        } else if arg == "-jar" {
            if let Some(value) = iter.next() {
                paths.push(value.into());
            }
            // Everything after the jar is passed to the program.
            break;
        } else if !arg.starts_with('-') {
            // Main class: the rest are program arguments.
            break;
        }
    }
    paths
}

fn existing_path(path: &Path) -> Option<PathBuf> {
    if path.as_os_str().is_empty() {
        return None;
    }
    match canonicalize(path) {
        Ok(path) => Some(path),
        Err(_) => {
            warn(&format!("ignoring missing path {}", path.display()));
            None
        }
    }
}

fn warn(message: &str) {
    eprintln!("eclipse-sandbox: warning: {message}");
}

fn absolute(path: &Path) -> Result<PathBuf> {
    match dunce::canonicalize(path) {
        Ok(path) => Ok(path),
        Err(_) => std::path::absolute(path)
            .with_context(|| format!("making {} absolute", path.display())),
    }
}

fn canonicalize(path: &Path) -> Result<PathBuf> {
    dunce::canonicalize(path).with_context(|| format!("{} does not exist", path.display()))
}

fn resolve_executable(executable: &OsStr) -> Result<PathBuf> {
    let path = Path::new(executable);
    let found = if path.components().count() > 1 || path.is_absolute() {
        Some(path.to_path_buf())
    } else {
        find_in_path(executable)
    };
    let Some(found) = found else {
        bail!("{} not found in PATH", path.display());
    };
    canonicalize(&found).with_context(|| format!("executable {}", found.display()))
}

fn find_in_path(name: &OsStr) -> Option<PathBuf> {
    let path = std::env::var_os("PATH")?;
    for dir in std::env::split_paths(&path) {
        let candidate = dir.join(name);
        if candidate.is_file() {
            return Some(candidate);
        }
        #[cfg(windows)]
        {
            let candidate = candidate.with_extension("exe");
            if candidate.is_file() {
                return Some(candidate);
            }
        }
    }
    None
}
