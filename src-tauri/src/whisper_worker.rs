use anyhow::{bail, Context, Result};
use std::{
    io::{Read, Write},
    path::{Path, PathBuf},
    process::{Child, Command, Stdio},
    sync::{
        mpsc::{self, Receiver, RecvTimeoutError, SyncSender},
        Mutex, MutexGuard, TryLockError,
    },
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};

const MAX_SAMPLES: usize = 30 * 16_000;
const MAX_TEXT: usize = 128 * 1024;
const WAIT_SLICE: Duration = Duration::from_millis(30);
const TIMEOUT: Duration = Duration::from_secs(90);

static WORKER: Mutex<Option<Worker>> = Mutex::new(None);

#[derive(PartialEq, Eq)]
struct Config {
    executable: PathBuf,
    model: PathBuf,
    language: String,
    hint: String,
}

struct Worker {
    config: Config,
    child: Child,
    input: Option<SyncSender<Vec<u8>>>,
    output: Receiver<Result<String>>,
    io: Option<JoinHandle<()>>,
}

impl Worker {
    fn spawn(config: Config) -> Result<Self> {
        let mut command = Command::new(&config.executable);
        command
            .arg(&config.model)
            .args([&config.language, &config.hint])
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::null());
        #[cfg(windows)]
        {
            use std::os::windows::process::CommandExt;
            command.creation_flags(0x08000000);
        }
        let mut child = command
            .spawn()
            .context("Не удалось запустить процесс Whisper")?;
        let mut stdin = child.stdin.take().expect("piped stdin");
        let mut stdout = child.stdout.take().expect("piped stdout");
        let (input, frames) = mpsc::sync_channel::<Vec<u8>>(1);
        let (responses, output) = mpsc::channel();
        let io = thread::Builder::new()
            .name("vasya-whisper".into())
            .spawn(move || {
                let ready = (|| {
                    let mut marker = [0];
                    stdout
                        .read_exact(&mut marker)
                        .context("Whisper не загрузил модель")?;
                    if marker != [b'R'] {
                        bail!("Неизвестный ответ при запуске Whisper");
                    }
                    Ok(String::new())
                })();
                let started = ready.is_ok();
                if responses.send(ready).is_err() || !started {
                    return;
                }
                while let Ok(frame) = frames.recv() {
                    let result = (|| {
                        stdin.write_all(&frame)?;
                        stdin.flush()?;
                        read_text(&mut stdout)
                    })();
                    let finished = result.is_ok();
                    if responses.send(result).is_err() || !finished {
                        return;
                    }
                }
            });
        match io {
            Ok(io) => Ok(Self {
                config,
                child,
                input: Some(input),
                output,
                io: Some(io),
            }),
            Err(error) => {
                let _ = child.kill();
                let _ = child.wait();
                Err(error.into())
            }
        }
    }

    fn receive(&self, deadline: Instant, cancelled: &impl Fn() -> bool) -> Result<String> {
        loop {
            check_wait(deadline, cancelled)?;
            match self.output.recv_timeout(WAIT_SLICE) {
                Ok(result) => {
                    check_wait(deadline, cancelled)?;
                    return result;
                }
                Err(RecvTimeoutError::Timeout) => {}
                Err(RecvTimeoutError::Disconnected) => bail!("Процесс Whisper завершился"),
            }
        }
    }
}

impl Drop for Worker {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
        // Close the sender before joining so the I/O thread can leave recv().
        self.input.take();
        if let Some(io) = self.io.take() {
            let _ = io.join();
        }
    }
}

fn read_text(mut output: impl Read) -> Result<String> {
    let mut length = [0; 4];
    output.read_exact(&mut length)?;
    let length = u32::from_le_bytes(length) as usize;
    if length > MAX_TEXT {
        bail!("Некорректная длина ответа Whisper");
    }
    let mut text = vec![0; length];
    output.read_exact(&mut text)?;
    Ok(std::str::from_utf8(&text)?.trim().to_owned())
}

fn check_wait(deadline: Instant, cancelled: &impl Fn() -> bool) -> Result<()> {
    if cancelled() || Instant::now() >= deadline {
        bail!("Распознавание Whisper отменено или превышено время ожидания");
    }
    Ok(())
}

fn worker_lock(
    deadline: Instant,
    cancelled: &impl Fn() -> bool,
) -> Result<MutexGuard<'static, Option<Worker>>> {
    loop {
        check_wait(deadline, cancelled)?;
        match WORKER.try_lock() {
            Ok(worker) => return Ok(worker),
            Err(TryLockError::WouldBlock) => thread::sleep(WAIT_SLICE),
            Err(TryLockError::Poisoned(_)) => bail!("Процесс Whisper недоступен"),
        }
    }
}

pub(crate) fn executable(cli: &Path) -> Option<PathBuf> {
    let name = match cli.file_name()?.to_str()? {
        "whisper-cli.exe" => "vasya-whisper.exe",
        "whisper-cli-baseline.exe" => "vasya-whisper-baseline.exe",
        _ => return None,
    };
    let helper = cli.with_file_name(name);
    helper.is_file().then_some(helper)
}

pub(crate) fn shutdown() {
    if let Ok(mut worker) = WORKER.lock() {
        *worker = None;
    }
}

pub(crate) fn recognize(
    executable: PathBuf,
    model: &Path,
    samples: &[i16],
    language: &str,
    hint: &str,
    cancelled: impl Fn() -> bool,
) -> Result<String> {
    if samples.is_empty() {
        return Ok(String::new());
    }
    if samples.len() > MAX_SAMPLES {
        bail!("Whisper принимает не более 30 секунд звука");
    }
    let deadline = Instant::now() + TIMEOUT;
    let config = Config {
        executable,
        model: model.to_owned(),
        language: language.to_owned(),
        hint: hint.to_owned(),
    };
    let mut slot = worker_lock(deadline, &cancelled)?;
    if slot.as_ref().is_none_or(|worker| worker.config != config) {
        *slot = None;
        let worker = Worker::spawn(config)?;
        worker.receive(deadline, &cancelled)?;
        *slot = Some(worker);
    }
    let mut frame = Vec::with_capacity(4 + samples.len() * 2);
    frame.extend_from_slice(&(samples.len() as u32).to_le_bytes());
    for sample in samples {
        frame.extend_from_slice(&sample.to_le_bytes());
    }
    let worker = slot.as_ref().expect("worker initialized above");
    let result = worker
        .input
        .as_ref()
        .expect("worker input is open")
        .send(frame)
        .context("Процесс Whisper завершился")
        .and_then(|()| worker.receive(deadline, &cancelled));
    if result.is_err() {
        // A cancelled or truncated exchange cannot be reused for the next audio frame.
        *slot = None;
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reads_utf8_and_rejects_invalid_frames() {
        let mut valid = 4u32.to_le_bytes().to_vec();
        valid.extend_from_slice("Да".as_bytes());
        assert_eq!(read_text(valid.as_slice()).unwrap(), "Да");
        assert!(read_text(&[4, 0, 0, 0, b'x'][..]).is_err());
        assert!(read_text(u32::MAX.to_le_bytes().as_slice()).is_err());
    }
}
