use sha2::{Digest, Sha256};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};

const MAGIC: &[u8] = b"RKFC1";
const MAX_RECORD: usize = 64 * 1024 * 1024;
static NEXT_TEMP: AtomicU64 = AtomicU64::new(0);

pub struct Cache {
    root: PathBuf,
}

impl Cache {
    pub fn new(root: &Path) -> Self {
        Self {
            root: root.to_owned(),
        }
    }

    fn path(&self, key: &[u8; 32]) -> PathBuf {
        let hex: String = key.iter().map(|b| format!("{b:02x}")).collect();
        self.root.join(&hex[..2]).join(&hex[2..])
    }

    pub fn read(&self, key: &[u8; 32]) -> Option<Vec<u8>> {
        self.read_slot(key, key)
    }

    pub(crate) fn read_slot(&self, slot: &[u8; 32], key: &[u8; 32]) -> Option<Vec<u8>> {
        let file = std::fs::File::open(self.path(slot)).ok()?;
        let mut bytes = Vec::new();
        file.take((MAX_RECORD + 70) as u64)
            .read_to_end(&mut bytes)
            .ok()?;
        let header = MAGIC.len() + 64;
        if bytes.len() < header
            || bytes.len() - header > MAX_RECORD
            || &bytes[..MAGIC.len()] != MAGIC
            || &bytes[MAGIC.len()..MAGIC.len() + 32] != key
        {
            return None;
        }
        let payload = &bytes[header..];
        if Sha256::digest(payload)[..] != bytes[MAGIC.len() + 32..header] {
            return None;
        }
        bytes.drain(..header);
        Some(bytes)
    }

    pub fn write(&self, key: &[u8; 32], payload: &[u8]) -> std::io::Result<()> {
        self.write_slot(key, key, payload)
    }

    pub(crate) fn write_slot(
        &self,
        slot: &[u8; 32],
        key: &[u8; 32],
        payload: &[u8],
    ) -> std::io::Result<()> {
        if payload.len() > MAX_RECORD {
            return Ok(());
        }
        let path = self.path(slot);
        let parent = path.parent().expect("cache shard");
        std::fs::create_dir_all(parent)?;
        let (temp, mut file) = loop {
            let temp = parent.join(format!(
                ".tmp-{}-{}",
                std::process::id(),
                NEXT_TEMP.fetch_add(1, Ordering::Relaxed)
            ));
            match std::fs::OpenOptions::new()
                .write(true)
                .create_new(true)
                .open(&temp)
            {
                Ok(file) => break (temp, file),
                Err(error) if error.kind() == std::io::ErrorKind::AlreadyExists => continue,
                Err(error) => return Err(error),
            }
        };
        let result = (|| {
            file.write_all(MAGIC)?;
            file.write_all(key)?;
            file.write_all(&Sha256::digest(payload))?;
            file.write_all(payload)?;
            drop(file);
            std::fs::rename(&temp, &path)
        })();
        if result.is_err() {
            let _ = std::fs::remove_file(&temp);
        }
        result
    }
}
