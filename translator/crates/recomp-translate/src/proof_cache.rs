use std::collections::BTreeMap;
use std::path::Path;

use rk_core::program::{Image, Program};
use rk_core::Addr;

use crate::cache::Cache;
use crate::cache_key::CacheKey;
use crate::{facts::Facts, EmitOptions, Job};

pub(crate) struct ProofCache {
    cache: Cache,
    slot: [u8; 32],
    key: [u8; 32],
    proofs: BTreeMap<Addr, bool>,
}

impl ProofCache {
    pub(crate) fn load(
        path: &Path,
        job: &Job<'_>,
        facts: &Facts,
        options: EmitOptions<'_>,
    ) -> Option<Self> {
        let mut slot = CacheKey::new(b"return-slot-proof-slot");
        slot.field(
            job.settings
                .module
                .as_ref()
                .map_or("", |module| module.key.as_str())
                .as_bytes(),
        );
        let slot = slot.finish();

        let mut key = CacheKey::new(b"return-slot-proof-v1");
        key.file(&std::env::current_exe().ok()?).ok()?;
        let Program {
            image,
            functions,
            tables,
            interior,
            noreturn_calls,
            configured_entries,
            entries,
            interior_by_function,
            region_entries,
            spans,
        } = job.program;
        let Image {
            target,
            base,
            size,
            data,
            exec_ranges,
            imports,
            relocations,
        } = image;
        key.field(data);
        key.value(&(target, base, size, exec_ranges, imports, relocations))
            .ok()?;
        key.value(&(
            functions,
            tables.iter().collect::<Vec<_>>(),
            interior,
            noreturn_calls,
            configured_entries,
            entries,
            interior_by_function,
            region_entries,
            spans,
        ))
        .ok()?;
        key.value(&(job.settings, job.native, facts)).ok()?;
        key.value(&(
            options.x87_mode as u8,
            options.switches.direct,
            options.switches.descriptors,
            options.switches.coalesce_roots,
            options.switches.x87_dynamic,
            options.return_stack_inputs,
        ))
        .ok()?;
        let key = key.finish();
        let cache = Cache::new(path);
        let proofs = cache
            .read_slot(&slot, &key)
            .and_then(|bytes| serde_json::from_slice(&bytes).ok())
            .unwrap_or_default();
        Some(Self {
            cache,
            slot,
            key,
            proofs,
        })
    }

    pub(crate) fn body_key(&self, proven: &std::collections::BTreeSet<Addr>) -> Option<[u8; 32]> {
        let mut key = CacheKey::new(b"emitted-body-v2");
        key.field(&self.key);
        key.value(proven).ok()?;
        Some(key.finish())
    }

    fn body_record(&self, module_key: &[u8; 32], addr: Addr) -> ([u8; 32], [u8; 32]) {
        let mut slot = CacheKey::new(b"emitted-function-slot-v2");
        slot.field(&self.slot);
        slot.field(&addr.to_le_bytes());
        let mut key = CacheKey::new(b"emitted-function-key-v2");
        key.field(module_key);
        key.field(&addr.to_le_bytes());
        (slot.finish(), key.finish())
    }

    pub(crate) fn load_body(&self, module_key: &[u8; 32], addr: Addr) -> Option<crate::BodyRow> {
        let (slot, key) = self.body_record(module_key, addr);
        let row: crate::BodyRow =
            serde_json::from_slice(&self.cache.read_slot(&slot, &key)?).ok()?;
        (row.0 == addr && row.1.addr == addr).then_some(row)
    }

    pub(crate) fn save_body(&self, module_key: &[u8; 32], row: &crate::BodyRow) -> bool {
        let (slot, key) = self.body_record(module_key, row.0);
        serde_json::to_vec(row)
            .is_ok_and(|bytes| self.cache.write_slot(&slot, &key, &bytes).is_ok())
    }

    pub(crate) fn get(&self, address: Addr) -> Option<bool> {
        self.proofs.get(&address).copied()
    }

    pub(crate) fn save(&self, proofs: &BTreeMap<Addr, bool>) -> bool {
        if proofs == &self.proofs {
            return true;
        }
        serde_json::to_vec(proofs)
            .is_ok_and(|bytes| self.cache.write_slot(&self.slot, &self.key, &bytes).is_ok())
    }
}
