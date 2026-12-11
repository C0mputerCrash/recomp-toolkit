use sha2::{Digest, Sha256};
use std::io::{self, Read, Write};
use std::path::Path;

pub struct CacheKey(Sha256);

impl CacheKey {
    pub fn new(domain: &[u8]) -> Self {
        let mut key = Self(Sha256::new());
        key.field(b"recomp-function-cache-v1");
        key.field(domain);
        key
    }

    pub fn field(&mut self, bytes: &[u8]) {
        self.0.update((bytes.len() as u64).to_le_bytes());
        self.0.update(bytes);
    }

    pub fn file(&mut self, path: &Path) -> std::io::Result<()> {
        let mut file = std::fs::File::open(path)?;
        let mut digest = Sha256::new();
        let mut buffer = [0u8; 65536];
        loop {
            let count = file.read(&mut buffer)?;
            if count == 0 {
                break;
            }
            digest.update(&buffer[..count]);
        }
        self.field(&digest.finalize());
        Ok(())
    }

    pub(crate) fn value(&mut self, value: &impl serde::Serialize) -> serde_json::Result<()> {
        struct HashWriter(Sha256);
        impl Write for HashWriter {
            fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
                self.0.update(bytes);
                Ok(bytes.len())
            }

            fn flush(&mut self) -> io::Result<()> {
                Ok(())
            }
        }

        let mut writer = HashWriter(Sha256::new());
        serde_json::to_writer(&mut writer, value)?;
        self.field(&writer.0.finalize());
        Ok(())
    }

    pub fn finish(self) -> [u8; 32] {
        self.0.finalize().into()
    }
}
