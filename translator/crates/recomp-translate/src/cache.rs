use sha2::{Digest, Sha256};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};

const MAGIC: &[u8] = b"RKFC1";
const KEY_END: usize = MAGIC.len() + 32;
const HEADER_SIZE: usize = KEY_END + 32;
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
        let mut file = std::fs::File::open(self.path(slot)).ok()?;
        let file_len = usize::try_from(file.metadata().ok()?.len()).ok()?;
        let payload_len = file_len.checked_sub(HEADER_SIZE)?;
        if payload_len > MAX_RECORD {
            return None;
        }
        let mut header = [0; HEADER_SIZE];
        file.read_exact(&mut header).ok()?;
        if !header.starts_with(MAGIC) || &header[MAGIC.len()..KEY_END] != key {
            return None;
        }
        let mut payload = vec![0; payload_len];
        file.read_exact(&mut payload).ok()?;
        if file.read(&mut [0]).ok()? != 0 || Sha256::digest(&payload)[..] != header[KEY_END..] {
            return None;
        }
        Some(payload)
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
            return Err(std::io::Error::new(
                std::io::ErrorKind::InvalidInput,
                "cache payload exceeds 64 MiB record limit",
            ));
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
            Ok(())
        })();
        drop(file);
        let result = result.and_then(|()| std::fs::rename(&temp, &path));
        if result.is_err() {
            let _ = std::fs::remove_file(&temp);
        }
        result
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn oversized_record_reports_failure() {
        let root = std::env::temp_dir().join(format!(
            "rk-cache-oversize-{}-{}",
            std::process::id(),
            NEXT_TEMP.fetch_add(1, Ordering::Relaxed)
        ));
        let cache = Cache::new(&root);
        let key = [7; 32];
        let payload = vec![0; MAX_RECORD + 1];
        let error = cache.write(&key, &payload).unwrap_err();
        assert_eq!(error.kind(), std::io::ErrorKind::InvalidInput);
        assert!(cache.read(&key).is_none());
        assert!(!root.exists());
    }

    #[test]
    fn record_roundtrip_and_rejection() {
        let root = std::env::temp_dir().join(format!(
            "rk-cache-test-{}-{}",
            std::process::id(),
            NEXT_TEMP.fetch_add(1, Ordering::Relaxed)
        ));
        let cache = Cache::new(&root);
        let slot = [1; 32];
        let key = [2; 32];
        assert!(cache.read_slot(&slot, &key).is_none());
        cache.write_slot(&slot, &key, b"proof").unwrap();
        assert_eq!(cache.read_slot(&slot, &key).as_deref(), Some(&b"proof"[..]));
        assert!(cache.read_slot(&slot, &[3; 32]).is_none());
        let path = cache.path(&slot);
        let mut bytes = std::fs::read(&path).unwrap();
        *bytes.last_mut().unwrap() ^= 1;
        std::fs::write(&path, &bytes).unwrap();
        assert!(cache.read_slot(&slot, &key).is_none());
        std::fs::write(&path, &bytes[..HEADER_SIZE - 1]).unwrap();
        assert!(cache.read_slot(&slot, &key).is_none());
        cache.write_slot(&slot, &key, b"").unwrap();
        assert_eq!(cache.read_slot(&slot, &key), Some(Vec::new()));
        std::fs::remove_dir_all(root).unwrap();
    }
}
