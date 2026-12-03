// Copyright © 2022-2026 Collabora, Ltd.
// SPDX-License-Identifier: MIT

use crate::ir::*;
use crate::model::RegByteSet;
use crate::ra;

use compiler::bitset::BitSet;
use compiler::dataflow::BackwardDataflow;
use rustc_hash::{FxHashMap, FxHashSet};
use std::cmp::Ord;
use std::collections::VecDeque;
use std::sync::Arc;

const MAX_DENSE_LIVENESS_CELLS: u64 = 64 * 1024 * 1024;

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct LiveBytes {
    pub reg: u32,
    pub mem: u32,
}

impl std::ops::Add<LiveBytes> for LiveBytes {
    type Output = LiveBytes;

    fn add(self, other: LiveBytes) -> LiveBytes {
        LiveBytes {
            reg: self.reg + other.reg,
            mem: self.mem + other.mem,
        }
    }
}

impl LiveBytes {
    fn get_mut(&mut self, is_mem: bool) -> &mut u32 {
        if is_mem { &mut self.mem } else { &mut self.reg }
    }

    pub fn max(self, other: LiveBytes) -> LiveBytes {
        LiveBytes {
            reg: self.reg.max(other.reg),
            mem: self.mem.max(other.mem),
        }
    }
}

/// Returns the number of extra bytes clobbered by this instruction that don't
/// appear in a fixed-reg source.
fn instr_extra_clobber_reg_bytes(model: &dyn Model, instr: &Instr) -> u8 {
    let clobber_regs = ra::instr_clobbered_regs(model, &instr.op);
    if clobber_regs.is_empty() {
        return 0;
    }

    // Call instructions don't have destinations
    assert!(instr.dsts().is_empty());

    let mut clobbered = RegByteSet::new();
    for reg in clobber_regs {
        clobbered.insert_range(reg.byte_range());
    }

    // Remove any fixed-reg sources
    for src in instr.srcs() {
        let SrcRef::SSA(vec) = &src.src_ref else {
            continue;
        };
        let Some(reg) = model.op_fixed_src_reg(&instr.op, src) else {
            continue;
        };

        let reg_bytes = reg.byte_range();
        let ssa_end = reg_bytes.start + u16::from(vec.bytes());
        debug_assert!(ssa_end <= reg_bytes.end);
        let ssa_bytes = reg_bytes.start..ssa_end;

        clobbered.remove_range(ssa_bytes);
    }

    clobbered.len().try_into().unwrap()
}

#[derive(Clone, Default)]
pub struct LiveSet {
    bytes: LiveBytes,
    set: FxHashSet<SSAValue>,
}

impl LiveSet {
    pub fn new() -> LiveSet {
        Default::default()
    }

    pub fn contains(&self, ssa: &SSAValue) -> bool {
        self.set.contains(ssa)
    }

    pub fn bytes(&self) -> LiveBytes {
        self.bytes
    }

    pub fn insert(&mut self, ssa: SSAValue) -> bool {
        if self.set.insert(ssa) {
            *self.bytes.get_mut(ssa.is_mem()) += u32::from(ssa.bytes());
            true
        } else {
            false
        }
    }

    pub fn iter(&self) -> impl Iterator<Item = &SSAValue> + use<'_> {
        self.set.iter()
    }

    pub fn remove(&mut self, ssa: &SSAValue) -> bool {
        if self.set.remove(ssa) {
            *self.bytes.get_mut(ssa.is_mem()) -= u32::from(ssa.bytes());
            true
        } else {
            false
        }
    }

    /// This method updates the live set for the given instruction, assuming a
    /// bottom-up walk of the instructions.  We assume that the live set
    /// represents the values live after the instruction and update it to
    /// represent the values live before the instruction.
    ///
    /// Since SSA values only ever have a single static definition, none of the
    /// SSA values written by this instruction are live before it and so can
    /// be removed from the live set.  All SSA values used by this instruction
    /// must be live before it and so they are added to the live set.
    /// Importantly, unlike updating the live set for a top-down walk, neither
    /// of those actions depends on global liveness analysis.
    ///
    /// The returned live bytes represent the maximum number of bytes live
    /// before, after, or during the execution of the given instruction. With
    /// the exception of OpCopy, the destinations of instructions are assumed
    /// to go live before sources are killed.  This can lead to slightly higher
    /// instantaneous pressure but gives the register allocator more freedom
    /// when making register choices.
    pub fn insert_instr_bottom_up(
        &mut self,
        model: &dyn Model,
        instr: &Instr,
    ) -> LiveBytes {
        if let Op::Copy(op) = &instr.op {
            // Copy is a special case and we always lower it to something
            // that has exact copy semantics and is able to fully handle
            // 8 and 16-bit destinations.  As such, we can treat it as
            // killing its sources before making its destinaion live.
            for ssa in op.iter_ssa_defs() {
                self.remove(ssa);
            }
            for ssa in op.iter_ssa_uses() {
                self.insert(*ssa);
            }
            self.bytes
        } else {
            for ssa in instr.iter_ssa_uses() {
                self.insert(*ssa);
            }

            let mut live = self.bytes;
            live.reg += u32::from(instr_extra_clobber_reg_bytes(model, instr));

            for ssa in instr.iter_ssa_defs() {
                if self.remove(ssa) {
                    *live.get_mut(ssa.is_mem()) +=
                        4_u32.saturating_sub(ssa.bytes().into());
                } else {
                    *live.get_mut(ssa.is_mem()) += 4;
                }
            }
            live
        }
    }

    /// This method updates the live set for the given instruction, assuming a
    /// top-down walk of the instructions.  We assume that the live set
    /// represents the values live before the instruction and update it to
    /// represent the values live after the instruction.
    ///
    /// Any SSA values written by this instruction are added to the set.  Any
    /// SSA values used (read or written) by this instruction are removed from
    /// the set if killed by this instruction.  (A value is killed if
    /// BlockLiveness::is_used_after_ip() returns false.)  Since this depends
    /// on liveness analysis, a BlockLiveness and the ip of the instruction
    /// are required.
    ///
    /// The returned live bytes represent the maximum number of bytes live
    /// before, after, or during the execution of the given instruction. With
    /// the exception of OpCopy, the destinations of instructions are assumed
    /// to go live before sources are killed.  This can lead to slightly higher
    /// instantaneous pressure but gives the register allocator more freedom
    /// when making register choices.
    pub fn insert_instr_top_down(
        &mut self,
        model: &dyn Model,
        ip: usize,
        instr: &Instr,
        bl: &BlockLiveness,
    ) -> LiveBytes {
        if let Op::Copy(op) = &instr.op {
            // Copy is a special case and we always lower it to something
            // that has exact copy semantics and is able to fully handle
            // 8 and 16-bit destinations.  As such, we can treat it as
            // killing its sources before making its destinaion live.
            for ssa in op.iter_ssa_uses() {
                if !bl.is_live_after_ip(ssa, ip) {
                    self.remove(ssa);
                }
            }
            let mut extra: LiveBytes = Default::default();
            for ssa in op.iter_ssa_defs() {
                if bl.is_live_after_ip(ssa, ip) {
                    self.insert(*ssa);
                } else {
                    *extra.get_mut(ssa.is_mem()) += u32::from(ssa.bytes());
                }
            }
            self.bytes + extra
        } else {
            let mut extra: LiveBytes = Default::default();
            for ssa in instr.iter_ssa_defs() {
                // For sub-register destinations, we assume that they
                // instantaneously use an entire register.  See also
                // BlockLiveness::get_instr_pressure().
                if bl.is_live_after_ip(ssa, ip) {
                    *extra.get_mut(ssa.is_mem()) +=
                        4_u32.saturating_sub(ssa.bytes().into());
                    self.insert(*ssa);
                } else {
                    *extra.get_mut(ssa.is_mem()) += 4;
                }
            }

            let mut live = self.bytes + extra;
            live.reg += u32::from(instr_extra_clobber_reg_bytes(model, instr));

            for ssa in instr.iter_ssa_uses() {
                if !bl.is_live_after_ip(ssa, ip) {
                    self.remove(ssa);
                }
            }

            live
        }
    }
}

impl std::fmt::Debug for LiveSet {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        let mut vec: Vec<_> = self.set.iter().cloned().collect();
        vec.sort_by_key(|ssa| ssa.idx());
        write!(f, "{vec:?}")
    }
}

impl FromIterator<SSAValue> for LiveSet {
    fn from_iter<T: IntoIterator<Item = SSAValue>>(iter: T) -> Self {
        let mut set = LiveSet::new();
        let iter = iter.into_iter();
        set.set.reserve(iter.size_hint().0);
        for ssa in iter {
            set.insert(ssa);
        }
        set
    }
}

impl Extend<SSAValue> for LiveSet {
    fn extend<T: IntoIterator<Item = SSAValue>>(&mut self, iter: T) {
        let iter = iter.into_iter();
        self.set.reserve(iter.size_hint().0);
        for ssa in iter {
            self.insert(ssa);
        }
    }
}

struct LivenessIndexMap {
    original_to_compact: Vec<u32>,
    compact_to_original: Vec<u32>,
}

#[derive(Clone)]
enum LivenessSetStorage {
    Dense {
        bits: BitSet<u32>,
        index_map: Option<Arc<LivenessIndexMap>>,
    },
    Sparse(FxHashSet<u32>),
}

#[derive(Clone)]
pub struct LivenessSet {
    storage: LivenessSetStorage,
}

impl LivenessSet {
    fn from_dense(
        bits: BitSet<u32>,
        index_map: Option<Arc<LivenessIndexMap>>,
    ) -> Self {
        Self {
            storage: LivenessSetStorage::Dense { bits, index_map },
        }
    }

    fn from_sparse(set: FxHashSet<u32>) -> Self {
        Self {
            storage: LivenessSetStorage::Sparse(set),
        }
    }

    fn new(sparse: bool, index_map: Option<Arc<LivenessIndexMap>>) -> Self {
        if sparse {
            Self::from_sparse(FxHashSet::default())
        } else {
            Self::from_dense(BitSet::new(), index_map)
        }
    }

    fn as_dense(&self) -> &BitSet<u32> {
        let LivenessSetStorage::Dense { bits, .. } = &self.storage else {
            unreachable!()
        };
        bits
    }

    fn as_sparse(&self) -> &FxHashSet<u32> {
        let LivenessSetStorage::Sparse(set) = &self.storage else {
            unreachable!()
        };
        set
    }

    pub fn contains(&self, idx: u32) -> bool {
        match &self.storage {
            LivenessSetStorage::Dense { bits, index_map } => {
                let bit_idx = match index_map {
                    Some(map) => *map
                        .original_to_compact
                        .get(idx as usize)
                        .unwrap_or(&u32::MAX),
                    None => idx,
                };
                bit_idx != u32::MAX && bits.contains(bit_idx)
            }
            LivenessSetStorage::Sparse(set) => set.contains(&idx),
        }
    }

    pub fn insert(&mut self, idx: u32) -> bool {
        match &mut self.storage {
            LivenessSetStorage::Dense { bits, index_map } => {
                let bit_idx = match index_map {
                    Some(map) => *map
                        .original_to_compact
                        .get(idx as usize)
                        .unwrap_or(&u32::MAX),
                    None => idx,
                };
                bit_idx != u32::MAX && bits.insert(bit_idx)
            }
            LivenessSetStorage::Sparse(set) => set.insert(idx),
        }
    }

    pub fn iter(&self) -> Box<dyn Iterator<Item = u32> + '_> {
        match &self.storage {
            LivenessSetStorage::Dense {
                bits,
                index_map: Some(map),
            } => Box::new(
                bits.iter().map(|idx| map.compact_to_original[idx as usize]),
            ),
            LivenessSetStorage::Dense {
                bits,
                index_map: None,
            } => Box::new(bits.iter()),
            LivenessSetStorage::Sparse(set) => Box::new(set.iter().copied()),
        }
    }

    pub fn retain(&mut self, mut keep: impl FnMut(u32) -> bool) {
        match &mut self.storage {
            LivenessSetStorage::Dense {
                bits,
                index_map: Some(map),
            } => {
                let mut retained = BitSet::new();
                for compact_idx in bits.iter() {
                    let original_idx =
                        map.compact_to_original[compact_idx as usize];
                    if keep(original_idx) {
                        retained.insert(compact_idx);
                    }
                }
                *bits = retained;
            }
            LivenessSetStorage::Dense {
                bits,
                index_map: None,
            } => bits.retain(keep),
            LivenessSetStorage::Sparse(set) => set.retain(|idx| keep(*idx)),
        }
    }

    fn len(&self) -> usize {
        match &self.storage {
            LivenessSetStorage::Dense { bits, .. } => bits.iter().count(),
            LivenessSetStorage::Sparse(set) => set.len(),
        }
    }

    pub fn is_empty(&self) -> bool {
        self.len() == 0
    }
}

impl Default for LivenessSet {
    fn default() -> Self {
        Self {
            storage: LivenessSetStorage::Dense {
                bits: BitSet::new(),
                index_map: None,
            },
        }
    }
}

impl PartialEq for LivenessSet {
    fn eq(&self, other: &Self) -> bool {
        if self.len() != other.len() {
            return false;
        }

        self.iter().all(|idx| other.contains(idx))
    }
}

#[derive(Default)]
pub struct BlockLiveness {
    defs: LivenessSet,
    uses: LivenessSet,
    last_use: FxHashMap<SSAValue, usize>,
    live_in: LivenessSet,
    live_out: LivenessSet,
    max_live: LiveBytes,
}

impl BlockLiveness {
    fn new(sparse: bool, index_map: Option<Arc<LivenessIndexMap>>) -> Self {
        Self {
            defs: LivenessSet::new(sparse, index_map.clone()),
            uses: LivenessSet::new(sparse, index_map.clone()),
            last_use: FxHashMap::default(),
            live_in: LivenessSet::new(sparse, index_map.clone()),
            live_out: LivenessSet::new(sparse, index_map),
            max_live: LiveBytes::default(),
        }
    }

    fn add_def(&mut self, ssa: SSAValue) {
        self.defs.insert(ssa.idx());
    }

    fn add_use(&mut self, ssa: SSAValue, ip: usize) {
        self.uses.insert(ssa.idx());
        self.last_use.insert(ssa, ip);
    }

    pub fn is_live_after_ip(&self, val: &SSAValue, ip: usize) -> bool {
        if self.live_out.contains(val.idx()) {
            true
        } else if let Some(last_use_ip) = self.last_use.get(val) {
            *last_use_ip > ip
        } else {
            false
        }
    }

    pub fn live_in_set(&self) -> &LivenessSet {
        &self.live_in
    }

    pub fn live_out_set(&self) -> &LivenessSet {
        &self.live_out
    }

    /// Returns true if @val is live-in to this block
    pub fn is_live_in(&self, val: &SSAValue) -> bool {
        self.live_in_set().contains(val.idx())
    }

    /// Returns true if @val is live-out of this block
    pub fn is_live_out(&self, val: &SSAValue) -> bool {
        self.live_out_set().contains(val.idx())
    }

    pub fn max_live_bytes(&self) -> LiveBytes {
        self.max_live
    }

    /// Returns the instantaneous pressure delta for the given instruction,
    /// assuming a top-down walk of the instructions.  This is the number of
    /// additional bytes which this instruction will instantaneously use.
    /// This includes any SSA values written by this instruction as well as
    /// padding bytes.  For OpBlend, this includes and any bytes clobbered.
    ///
    /// For OpCopy, the does not include any source SSA values which are killed
    /// by this instruction.  For all other instructions, however, we assume
    /// that the destinations go live before the sources are killed and so the
    /// instantaneous pressure includes both sources and destinations.
    pub fn get_instr_pressure_top_down(
        &self,
        model: &dyn Model,
        ip: usize,
        instr: &Instr,
    ) -> u8 {
        let mut bytes = 0_u8;
        if let Op::Copy(op) = &instr.op {
            // Copy is a special case and we always lower it to something
            // that has exact copy semantics and is able to fully handle
            // 8 and 16-bit destinations.  As such, we can treat it as
            // killing its sources before making its destinaion live.
            for ssa in op.iter_ssa_defs() {
                bytes += ssa.bytes();
            }
            for ssa in op.iter_ssa_uses() {
                if !self.is_live_after_ip(ssa, ip) {
                    bytes = bytes.saturating_sub(ssa.bytes());
                }
            }
        } else {
            // For sub-register destinations, we assume that they
            // instantaneously use an entire register.  This restriction is
            // only really needed for message instructions but the increase
            // in pressure of 1/2 or 3/4 of a register isn't important and
            // we have don't have access to the model here to be able to
            // tell the difference.
            for dst in instr.dsts() {
                if let DstRef::SSA(vec) = &dst.dst_ref {
                    bytes += vec.comps() * 4;
                }
            }
            bytes += instr_extra_clobber_reg_bytes(model, instr);
        }
        bytes
    }
}

pub struct Liveness {
    blocks: Vec<BlockLiveness>,
    max_live: LiveBytes,
}

impl Liveness {
    pub fn for_shader(s: &Shader) -> Liveness {
        let ssa_count = s.ssa_alloc.count() as usize;
        let dense_cells = u64::from(s.ssa_alloc.count())
            .saturating_mul(s.blocks.len() as u64);
        let mut sparse = dense_cells > MAX_DENSE_LIVENESS_CELLS;
        let mut index_map = None;

        if sparse {
            // Most SSA values in large shaders are local to a single block.
            let mut def_blocks = vec![u32::MAX; ssa_count];
            let mut crosses_blocks = vec![false; ssa_count];
            for (bi, block) in s.blocks.iter().enumerate() {
                for instr in &block.instrs {
                    for ssa in instr.iter_ssa_defs() {
                        let idx = ssa.idx() as usize;
                        def_blocks[idx] = bi as u32;
                        if matches!(&instr.op, Op::PhiDst(_)) {
                            crosses_blocks[idx] = true;
                        }
                    }
                }
            }

            for (bi, block) in s.blocks.iter().enumerate() {
                for instr in &block.instrs {
                    for ssa in instr.iter_ssa_uses() {
                        let idx = ssa.idx() as usize;
                        if def_blocks[idx] != bi as u32 {
                            crosses_blocks[idx] = true;
                        }
                    }
                }
            }

            let mut original_to_compact = vec![u32::MAX; ssa_count];
            let mut compact_to_original = Vec::new();
            for (idx, crosses) in crosses_blocks.into_iter().enumerate() {
                if crosses {
                    original_to_compact[idx] = compact_to_original.len() as u32;
                    compact_to_original.push(idx as u32);
                }
            }

            let compact_cells = (compact_to_original.len() as u64)
                .saturating_mul(s.blocks.len() as u64);
            if compact_cells <= MAX_DENSE_LIVENESS_CELLS {
                sparse = false;
                index_map = Some(Arc::new(LivenessIndexMap {
                    original_to_compact,
                    compact_to_original,
                }));
            }
        }

        let mut l = Liveness {
            blocks: Vec::new(),
            max_live: Default::default(),
        };

        for b in s.blocks.iter() {
            let mut bl = BlockLiveness::new(sparse, index_map.clone());

            for (ip, instr) in b.instrs.iter().enumerate() {
                for ssa in instr.iter_ssa_uses() {
                    bl.add_use(*ssa, ip);
                }
                for ssa in instr.iter_ssa_defs() {
                    bl.add_def(*ssa);
                }
            }

            l.blocks.push(bl);
        }
        assert!(l.blocks.len() == s.blocks.len());

        if sparse {
            let mut worklist: VecDeque<usize> =
                (0..s.blocks.len()).rev().collect();
            let mut queued = vec![true; s.blocks.len()];

            while let Some(bi) = worklist.pop_front() {
                queued[bi] = false;

                let mut live_out = FxHashSet::default();
                for &succ in s.blocks.succ_indices(bi) {
                    live_out.extend(
                        l.blocks[succ].live_in.as_sparse().iter().copied(),
                    );
                }

                let mut live_in = l.blocks[bi].uses.as_sparse().clone();
                live_in.extend(
                    live_out
                        .iter()
                        .copied()
                        .filter(|idx| !l.blocks[bi].defs.contains(*idx)),
                );

                let out_changed =
                    l.blocks[bi].live_out.as_sparse() != &live_out;
                let in_changed = l.blocks[bi].live_in.as_sparse() != &live_in;

                if out_changed {
                    l.blocks[bi].live_out = LivenessSet::from_sparse(live_out);
                }

                if in_changed {
                    l.blocks[bi].live_in = LivenessSet::from_sparse(live_in);
                    for &pred in s.blocks.pred_indices(bi) {
                        if !queued[pred] {
                            queued[pred] = true;
                            worklist.push_back(pred);
                        }
                    }
                }
            }
        } else {
            let mut live_in: Vec<BitSet<u32>> =
                (0..s.blocks.len()).map(|_| Default::default()).collect();
            let mut live_out: Vec<BitSet<u32>> =
                (0..s.blocks.len()).map(|_| Default::default()).collect();
            BackwardDataflow {
                cfg: &s.blocks,
                block_in: &mut live_in[..],
                block_out: &mut live_out[..],
                transfer: |block_idx, _, live_in, live_out| {
                    let bl = &l.blocks[block_idx];
                    live_in.union_with(
                        (live_out.s(..) | bl.uses.as_dense().s(..))
                            - bl.defs.as_dense().s(..),
                    )
                },
                join: |live_out, succ_live_in| {
                    *live_out |= succ_live_in.s(..);
                },
            }
            .solve();

            for ((bl, b_live_in), b_live_out) in l
                .blocks
                .iter_mut()
                .zip(live_in.into_iter())
                .zip(live_out.into_iter())
            {
                bl.live_in =
                    LivenessSet::from_dense(b_live_in, index_map.clone());
                bl.live_out =
                    LivenessSet::from_dense(b_live_out, index_map.clone());
            }
        }

        // Now that we have live sets, compute the max live per-block and
        // for the whold shader.
        let mut block_live_out: Vec<LiveSet> = Vec::new();
        for (bi, bb) in s.blocks.iter().enumerate() {
            let bl = &mut l.blocks[bi];
            let mut live = LiveSet::new();

            // Predecessors are added block order so we can just grab the first
            // one (if any) and it will be a block we've processed.
            if let Some(pred_idx) = s.blocks.pred_indices(bi).first() {
                let pred_out = &block_live_out[*pred_idx];
                live = pred_out
                    .iter()
                    .cloned()
                    .filter(|ssa| bl.is_live_in(ssa))
                    .collect();
            }

            for (ip, instr) in bb.instrs.iter().enumerate() {
                let live_at_instr =
                    live.insert_instr_top_down(s.model, ip, instr, bl);
                bl.max_live = bl.max_live.max(live_at_instr);
            }
            l.max_live = l.max_live.max(bl.max_live);

            assert!(block_live_out.len() == bi);
            block_live_out.push(live);
        }

        l
    }

    pub fn block(&self, idx: usize) -> &BlockLiveness {
        &self.blocks[idx]
    }

    pub fn max_live_bytes(&self) -> LiveBytes {
        self.max_live
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::model::model_for_arch;
    use crate::ops::OpMov;
    use crate::ssa_value::{AllocSSA, SSAValueAllocator};
    use compiler::cfg::CFGBuilder;
    use rustc_hash::FxBuildHasher;

    #[test]
    fn compact_liveness_set_preserves_original_ssa_indices() {
        let index_map = Arc::new(LivenessIndexMap {
            original_to_compact: vec![u32::MAX, 0, u32::MAX, 1],
            compact_to_original: vec![1, 3],
        });
        let mut compact = LivenessSet::new(false, Some(index_map));
        let mut sparse = LivenessSet::new(true, None);

        assert!(compact.insert(3));
        assert!(!compact.insert(2));
        assert!(compact.contains(3));
        assert!(!compact.contains(2));
        assert!(sparse.insert(3));
        assert!(compact == sparse);

        compact.retain(|idx| idx != 3);
        assert!(compact.is_empty());
        assert!(!sparse.is_empty());
    }

    #[test]
    fn large_shader_compacts_cross_block_liveness() {
        const BLOCK_COUNT: usize = 24_484;
        const SSA_COUNT: usize = 553_064;

        let model = model_for_arch(9, std::ptr::null()).unwrap();
        let mut ssa_alloc = SSAValueAllocator::default();
        for _ in 0..(SSA_COUNT - BLOCK_COUNT - 1) {
            ssa_alloc.alloc_ssa(32);
        }
        let local_values: Vec<_> =
            (0..BLOCK_COUNT).map(|_| ssa_alloc.alloc_ssa(32)).collect();
        let shared = ssa_alloc.alloc_ssa(32);

        let mut label_alloc = LabelAllocator::default();
        let mut cfg: CFGBuilder<_, _, FxBuildHasher> = CFGBuilder::new();
        let mut prev_label = None;
        for (block_idx, local) in local_values.into_iter().enumerate() {
            let label = label_alloc.alloc();
            let mut instrs = Vec::with_capacity(2);
            if block_idx == 0 {
                instrs.push(
                    OpMov {
                        dst: shared.into(),
                        dst_type: DataType::I32,
                        src: 0_u32.into(),
                    }
                    .into(),
                );
            }
            instrs.push(
                OpMov {
                    dst: local.into(),
                    dst_type: DataType::I32,
                    src: shared.into(),
                }
                .into(),
            );
            cfg.add_node(label, BasicBlock { label, instrs });
            if let Some(prev_label) = prev_label {
                cfg.add_edge(prev_label, label);
            }
            prev_label = Some(label);
        }

        let shader = Shader {
            model: &*model,
            ssa_alloc,
            phi_alloc: Default::default(),
            blocks: cfg.as_cfg(false),
            info: ShaderInfo::default(),
            constant_pool: None,
        };
        let live = Liveness::for_shader(&shader);
        let middle_block = BLOCK_COUNT / 2;

        assert!(live.block(0).is_live_out(&shared));
        assert!(live.block(middle_block).is_live_in(&shared));
        assert!(!live.block(BLOCK_COUNT - 1).is_live_out(&shared));
        assert!(matches!(
            &live.blocks[middle_block].live_in.storage,
            LivenessSetStorage::Dense {
                index_map: Some(_),
                ..
            }
        ));
    }
}
