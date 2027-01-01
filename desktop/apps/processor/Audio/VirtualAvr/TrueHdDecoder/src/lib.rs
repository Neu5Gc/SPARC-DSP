//! Receiver/diagnostic thread only. Never called by an audio callback.
use std::{ffi::c_char, panic::{catch_unwind, AssertUnwindSafe}, slice};
use truehd::process::{decode::Decoder, extract::Frame, parse::Parser, PresentationMap, PresentationType};
use truehd::structs::{channel::ChannelLabel, sync::{MajorSyncInfo, MAJOR_SYNC_FBA}};

type Result<T> = std::result::Result<T, String>;
const AUTO: u32 = u32::MAX;
mod atmos;

// All codes are raw TrueHD codes, NOT AC-3 acmod/dialnorm/downmix codes.
// PCM is lossless reference output: no dialnorm, DRC, mix or user gain applied.
#[repr(C)]
#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
pub struct Programme {
    pub format_flags: u16, pub six_assignment: u8, pub substream_info: u8,
    pub eight_assignment: u16, pub extended_info: u8, pub substreams: u8,
    pub presentation_masks: [u8;4], pub controls: u8, pub dialogue_norm: [u8;3],
    pub mix_level: [u8;3], pub source_format: [u8;2], pub heavy_drc: i8, pub drc: i8,
    pub modifiers: [u8;3], pub multi_channel: u8, pub reserved: [u8;5],
}
#[repr(C)]
#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
pub struct Info {
    pub version: u32, pub samples: u32, pub rate: u32, pub channels: u32,
    pub first_sample: u64, pub sequence: u64, pub input_timing: u32,
    pub presentation: u32, pub duplicate: u32, pub boundary: u32,
    pub labels: [u32;16], pub programme: Programme,
}
fn programme(sync: &MajorSyncInfo) -> Result<Programme> {
    programme_snapshot(sync,false)
}
fn programme_snapshot(sync: &MajorSyncInfo,objects:bool) -> Result<Programme> {
    if sync.format_sync != MAJOR_SYNC_FBA { return Err("only FBA TrueHD is admitted; FBB channel order is not inferred".into()); }
    let cm = sync.channel_meaning.fba().ok_or("missing FBA channel meaning")?;
    if !objects && (cm.extra_channel_meaning_present || cm.extra_channel_meaning.is_some()) {
        return Err("TrueHD extended/object/ISF channel meaning requires the Atmos integration contract".into());
    }
    if cm.reserved1 || cm.reserved2 { return Err("unknown TrueHD programme controls".into()); }
    let map = PresentationMap::for_format_sync(sync.format_sync, sync.substream_info, sync.extended_substream_info);
    Ok(Programme {
        format_flags: sync.flags, six_assignment: sync.format_info.sixch_decoder_channel_assignment,
        substream_info: sync.substream_info, eight_assignment: sync.format_info.eightch_decoder_channel_assignment,
        extended_info: sync.extended_substream_info, substreams: sync.substreams.try_into().map_err(|_| "substream bound")?,
        presentation_masks: map.masks,
        controls: u8::from(cm.twoch_control_enabled) | (u8::from(cm.sixch_control_enabled)<<1) | (u8::from(cm.eightch_control_enabled)<<2),
        dialogue_norm: [cm.twoch_dialogue_norm, cm.sixch_dialogue_norm, cm.eightch_dialogue_norm],
        mix_level: [cm.twoch_mix_level, cm.sixch_mix_level, cm.eightch_mix_level],
        source_format: [cm.sixch_source_format, cm.eightch_source_format],
        heavy_drc: cm.heavy_drc_start_up_gain, drc: cm.drc_start_up_gain,
        modifiers: [sync.format_info.twoch_decoder_channel_modifier, sync.format_info.sixch_decoder_channel_modifier, sync.format_info.eightch_decoder_channel_modifier],
        multi_channel: u8::from(sync.format_info.sixch_multi_channel_type) | (u8::from(sync.format_info.eightch_multi_channel_type)<<1),
        ..Default::default()
    })
}
fn label(label: ChannelLabel) -> u32 {
    use ChannelLabel::*;
    match label { L=>1,R=>2,C=>3,LFE=>4,Ls=>5,Rs=>6,Tfl=>7,Tfr=>8,Tsl=>9,Tsr=>10,Tbl=>11,Tbr=>12,
        Lsc=>13,Rsc=>14,Lb=>15,Rb=>16,Cb=>17,Tc=>18,Lsd=>19,Rsd=>20,Lw=>21,Rw=>22,Tfc=>23,LFE2=>24 }
}
struct State {
    parser: Parser, decoder: Decoder, requested: u32, sync: Option<MajorSyncInfo>,
    sequence: u64, samples: u64, failed: bool,
}
impl State {
    fn new(requested: u32) -> Result<Self> {
        if requested != AUTO && requested > 3 { return Err("presentation must be 0..3 or AUTO".into()); }
        let mut parser = Parser::default(); let mut decoder = Decoder::default();
        parser.set_fail_level(log::Level::Warn); decoder.set_fail_level(log::Level::Warn);
        // Parse every declared substream so unsupported metadata is never hidden
        // by requesting the compatibility stereo/downmix presentation.
        parser.set_required_presentations(&[true;4]);
        Ok(Self { parser, decoder, requested, sync: None, sequence:0, samples:0, failed:false })
    }
    fn process(&mut self, bytes: &[u8]) -> Result<(Info, [[i32;16];160])> {
        if self.failed { return Err("TrueHD state is poisoned; restart parser and decoder together".into()); }
        if bytes.len()<8 || bytes.len()>8190 || ((u16::from_be_bytes([bytes[0],bytes[1]])&0xfff) as usize)*2 != bytes.len() {
            return Err("expected exactly one bounded, complete TrueHD access unit".into());
        }
        let frame=Frame { timestamp:None, data:bytes.into(), index:self.sequence, offset:0 };
        let unit=self.parser.parse(&frame).map_err(|e|format!("TrueHD parse: {e}"))?;
        if let Some(sync)=&unit.major_sync_info { self.sync=Some(sync.clone()); }
        let sync=self.sync.as_ref().ok_or("major sync required before TrueHD continuation")?;
        let programme=programme(sync)?;
        if unit.extra_data.as_ref().is_some_and(|data| data.evo_frame.is_some() || data.payload.is_some()) {
            return Err("TrueHD Evolution/object/opaque metadata was retained by the parser but is not admitted for channel output".into());
        }
        let map=PresentationMap::for_format_sync(sync.format_sync,sync.substream_info,sync.extended_substream_info);
        let selected=if self.requested==AUTO { map.max_independent_presentation().ok_or("no independent TrueHD presentation")? } else { self.requested as usize };
        if matches!(map.presentation_type_by_index(selected),PresentationType::Invalid|PresentationType::CopyOf(_)) {
            return Err("requested TrueHD presentation is absent or an alias; implicit fallback is forbidden".into());
        }
        if selected==3 { return Err("16-channel/Atmos presentation requires object/ISF integration".into()); }
        let mut required=[false;4]; required[selected]=true;
        let mut decoded=self.decoder.decode_presentations(&unit,&required).map_err(|e|format!("TrueHD decode: {e}"))?;
        let out=decoded[selected].take().ok_or("decoder did not return the requested TrueHD presentation")?;
        if out.sample_length==0 || out.sample_length>160 || out.channel_count==0 || out.channel_count>16
            || out.channel_labels.len()!=out.channel_count || !out.oamd.is_empty() {
            return Err("unsupported TrueHD PCM inventory or object metadata".into());
        }
        if ![44100,48000,88200,96000,176400,192000].contains(&out.sampling_frequency) {
            return Err("unsupported TrueHD source sample rate".into());
        }
        let mut info=Info { version:1, samples:out.sample_length as u32, rate:out.sampling_frequency,
            channels:out.channel_count as u32, first_sample:self.samples, sequence:self.sequence,
            input_timing:unit.input_timing.into(), presentation:selected as u32, duplicate:out.is_duplicate.into(),
            boundary:u32::from(unit.has_valid_branch) | (u32::from(unit.has_invalid_branch)<<1) | (u32::from(out.substream_info_changed)<<2), programme,
            ..Default::default() };
        for (i,name) in out.channel_labels.iter().enumerate() {
            info.labels[i]=label(*name);
            if info.labels[..i].contains(&info.labels[i]) { return Err("duplicate TrueHD channel identity".into()); }
        }
        let mut pcm=[[0;16];160];
        for (dst,src) in pcm.iter_mut().zip(&out.pcm_data).take(out.sample_length) {
            for ch in 0..out.channel_count {
                if !(-8388608..=8388607).contains(&src[ch]) { return Err("TrueHD output exceeds signed 24-bit PCM".into()); }
                dst[ch]=src[ch];
            }
        }
        self.sequence=self.sequence.checked_add(1).ok_or("TrueHD sequence overflow")?;
        if !out.is_duplicate { self.samples=self.samples.checked_add(out.sample_length as u64).ok_or("TrueHD clock overflow")?; }
        Ok((info,pcm))
    }
}
unsafe fn error_text(dst:*mut c_char, capacity:usize, message:&str) {
    if !dst.is_null() && capacity>0 { let count=message.len().min(capacity-1);
        unsafe { std::ptr::copy_nonoverlapping(message.as_ptr(),dst.cast(),count); *dst.add(count)=0; }
    }
}
#[unsafe(no_mangle)]
pub extern "C" fn sparc_truehd_create(presentation:u32)->*mut std::ffi::c_void {
    match catch_unwind(||State::new(presentation)) { Ok(Ok(state))=>Box::into_raw(Box::new(state)).cast(), _=>std::ptr::null_mut() }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn sparc_truehd_destroy(state:*mut std::ffi::c_void) {
    if !state.is_null() { unsafe { drop(Box::from_raw(state.cast::<State>())); } }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn sparc_truehd_process(state:*mut std::ffi::c_void, data:*const u8, length:usize,
    pcm:*mut i32, capacity:usize, info:*mut Info, error:*mut c_char, error_capacity:usize)->i32 {
    if state.is_null() || data.is_null() || pcm.is_null() || info.is_null() || capacity<2560 || !(8..=8190).contains(&length) {
        unsafe { error_text(error,error_capacity,"invalid TrueHD ABI argument/bound"); } return -1;
    }
    unsafe { *info=Info::default(); std::ptr::write_bytes(pcm,0,2560); }
    let state=unsafe { &mut *state.cast::<State>() };
    let result=catch_unwind(AssertUnwindSafe(||state.process(unsafe { slice::from_raw_parts(data,length) })));
    match result {
        Ok(Ok((result,output)))=> { unsafe { *info=result; std::ptr::copy_nonoverlapping(output.as_ptr().cast::<i32>(),pcm,2560); } 0 },
        failure=> { state.failed=true; let message=match failure { Ok(Err(e))=>e, _=>"TrueHD decoder panic contained; restart required".into() };
            unsafe { error_text(error,error_capacity,&message); } -1 }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use truehd::process::EXAMPLE_DATA;
    fn units()->Vec<&'static [u8]> { vec![&EXAMPLE_DATA[16..100],&EXAMPLE_DATA[100..120]] }
    #[test] fn ffi_layout(){assert_eq!(std::mem::size_of::<Programme>(),32);assert_eq!(std::mem::size_of::<Info>(),144);}
    #[test] fn lossless_pcm_and_programme_clock(){
        let mut state=State::new(AUTO).unwrap();let mut hash=0xcbf29ce484222325_u64;
        for (index,bytes) in units().into_iter().enumerate(){
            let (info,pcm)=state.process(bytes).unwrap();
            assert_eq!((info.samples,info.rate,info.channels,info.presentation),(40,48000,2,0));
            assert_eq!(info.first_sample,index as u64*40);assert_eq!(info.labels[..2],[1,2]);
            for row in &pcm[..40] { for value in &row[..2] { for byte in value.to_le_bytes(){hash=(hash^u64::from(byte)).wrapping_mul(0x100000001b3);} } }
            assert!(pcm[40..].iter().flatten().all(|v|*v==0));
        }
        // Same pinned FBA output as the independent stage2 feasibility probe.
        // This is a regression identity, NOT a Dolby/native lossless oracle.
        assert_eq!(hash,0x5e248070c1ef30e5);
    }
    #[test] fn absent_presentation_never_falls_back(){
        for requested in [1,2,3] {let mut state=State::new(requested).unwrap();assert!(state.process(units()[0]).unwrap_err().contains("absent"));}
        assert!(State::new(4).is_err());
    }
    #[test] fn no_continuation_without_major_sync(){assert!(State::new(AUTO).unwrap().process(units()[1]).is_err());}
    #[test] fn malformed_lengths_and_crc_refused(){
        let input=units()[0];
        for length in 0..input.len(){assert!(State::new(AUTO).unwrap().process(&input[..length]).is_err());}
        let mut corrupt=input.to_vec();corrupt[14]^=1;assert!(State::new(AUTO).unwrap().process(&corrupt).is_err());
        let mut extra=input.to_vec();extra.extend([0,0]);assert!(State::new(AUTO).unwrap().process(&extra).is_err());
    }
    #[test] fn typed_truehd_codes_not_ac3(){
        let mut sync=MajorSyncInfo {format_sync:MAJOR_SYNC_FBA,..Default::default()};
        if let truehd::structs::channel::ChannelMeaning::Fba(ref mut cm)=sync.channel_meaning {cm.twoch_dialogue_norm=63;cm.sixch_dialogue_norm=31;cm.twoch_control_enabled=true;}
        let p=programme(&sync).unwrap();assert_eq!(p.dialogue_norm,[63,31,0]);assert_eq!(p.controls,1);
        if let truehd::structs::channel::ChannelMeaning::Fba(ref mut cm)=sync.channel_meaning {cm.extra_channel_meaning_present=true;}
        assert!(programme(&sync).unwrap_err().contains("Atmos"));
        sync.format_sync=truehd::structs::sync::MAJOR_SYNC_FBB;assert!(programme(&sync).is_err());
    }
    #[test] fn abi_failure_poison_and_fresh_recovery(){unsafe{
        let state=sparc_truehd_create(AUTO);let mut pcm=[123;2560];let mut info=Info::default();let mut error=[0_i8;256];
        let bad=[0_u8;8];
        assert_eq!(sparc_truehd_process(state,bad.as_ptr(),bad.len(),pcm.as_mut_ptr(),pcm.len(),&mut info,error.as_mut_ptr(),error.len()),-1);
        assert!(pcm.iter().all(|v|*v==0));
        let input=units()[0];assert_eq!(sparc_truehd_process(state,input.as_ptr(),input.len(),pcm.as_mut_ptr(),pcm.len(),&mut info,error.as_mut_ptr(),error.len()),-1);
        sparc_truehd_destroy(state);
        let fresh=sparc_truehd_create(AUTO);
        assert_eq!(sparc_truehd_process(fresh,input.as_ptr(),input.len(),pcm.as_mut_ptr(),pcm.len(),&mut info,error.as_mut_ptr(),error.len()),0);
        assert_eq!(info.first_sample,0);sparc_truehd_destroy(fresh);
    }}
}
