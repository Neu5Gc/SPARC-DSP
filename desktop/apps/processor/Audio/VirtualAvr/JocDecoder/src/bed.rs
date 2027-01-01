//! Receiver-thread channel decoder. No channel-count guessing or OS codec dependency.
use super::*;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct BedMetadata {
    pub codec: u8, pub acmod: u8, pub bsmod: u8, pub dialnorm: u8, pub compr: u8,
    pub downmix: [u8; 6], pub policy: u8,
}
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct BedInfo {
    pub version: u32, pub samples: u32, pub channels: u32, pub mask: u32,
    pub first_sample: u64, pub metadata: BedMetadata,
}
impl Default for BedMetadata {
    fn default() -> Self { Self { codec: 0, acmod: 0, bsmod: 255, dialnorm: 31,
        compr: 255, downmix: [255; 6], policy: 3 } }
}
fn downmix_codes(m: DownmixMetadata) -> [u8; 6] {
    [m.dmixmod, m.ltrt_center_mix_level, m.loro_center_mix_level,
     m.ltrt_surround_mix_level, m.loro_surround_mix_level, m.lfe_mix_level_code].map(|v| v.unwrap_or(255))
}
fn indexed(bytes: &[u8]) -> Result<(Vec<SyncframeIndexEntry>, AccessUnitIndex)> {
    let frames = index_syncframes(bytes)?;
    let units = group_access_units(&frames)?;
    if units.len() != 1 || units[0].sample_rate != 48000 || units[0].samples != 1536 {
        return Err("channel decoder requires one complete 48k/1536-sample access unit".into());
    }
    let last = frames.last().ok_or("empty channel access unit")?;
    if last.offset + last.header.frame_size != bytes.len() {
        return Err("trailing channel access-unit bytes".into());
    }
    Ok((frames, units[0]))
}
fn kind(bytes: &[u8]) -> Result<i32> {
    let (frames, unit) = indexed(bytes)?;
    // A malformed/advertised/incomplete JOC carrier remains an error, never BED fallback.
    if parse_joc_access_unit(bytes, &frames, unit)?.is_some() { return Ok(3); }
    // Non-JOC does not mean metadata-free. Unimplemented EMDF payloads must not disappear.
    for entry in &frames {
        let frame=&bytes[entry.offset..entry.offset+entry.header.frame_size];
        if classify_aux_emdf(frame)?.is_some_and(|c| !matches!(c,openjoc_emdf::CarrierClassification::NonEmdf)) {
            return Err("channel stream carries unimplemented EMDF metadata".into());
        }
        if entry.header.stream_type != StreamType::LegacyIndependent {
            let mut carried_metadata=false;
            inspect_audio_block_carriers(frame,|carrier| {
                if let Some(skip)=carrier.skip_field.as_ref() {
                    carried_metadata |= !matches!(classify_skip_field_emdf(skip),openjoc_emdf::CarrierClassification::NonEmdf);
                }
            })?;
            if carried_metadata { return Err("channel stream carries unimplemented skip-field EMDF metadata".into()); }
        }
    }
    if frames[0].header.stream_type == StreamType::LegacyIndependent {
        if frames.len() != 1 { return Err("non-JOC mixed AC-3/dependent presentation is not admitted".into()); }
        Ok(1)
    } else { Ok(2) }
}
fn lane(location: ChannelLocation) -> Result<(usize, u32)> {
    Ok(match location {
        ChannelLocation::Left => (0, 1), ChannelLocation::Right => (1, 2),
        ChannelLocation::Centre => (2, 4), ChannelLocation::Lfe(0) => (3, 8),
        ChannelLocation::LeftBack => (4, 16), ChannelLocation::RightBack => (5, 32),
        ChannelLocation::LeftSurround => (6, 512), ChannelLocation::RightSurround => (7, 1024),
        ChannelLocation::Other(3) => (8, 256),
        _ => return Err(format!("unimplemented channel identity {}; no downmix substituted", location.label()).into()),
    })
}
pub struct BedDecoder {
    core: JocAccessUnitPcmDecoder, ac3: AudioPcmSynthesizer, dither: Vec<f64>,
    next_sample: u64, topology: Option<(u32, u8)>, failed: bool,
}
impl BedDecoder {
    fn new() -> Self {
        let mut seed = 0x6d2b79f5_u32;
        let dither = (0..32768).map(|_| {seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
            (f64::from(seed)/f64::from(u32::MAX)-0.5)*0.5}).collect();
        Self { core: JocAccessUnitPcmDecoder::new(), ac3: AudioPcmSynthesizer::default(),
            dither, next_sample: 0, topology: None, failed: false }
    }
    fn decode(&mut self, bytes: &[u8], pcm: &mut [f32]) -> Result<BedInfo> {
        if self.failed { return Err("channel decoder requires reset after failure".into()); }
        let codec = kind(bytes)?;
        if codec == 3 { return Err("JOC requires the object decoder; channel fallback refused".into()); }
        let (frames, unit) = indexed(bytes)?;
        let bsi = parse_bsi(&bytes[frames[0].offset..frames[0].offset+frames[0].header.frame_size])?;
        if bsi.audio_coding_mode == 0 { return Err("dual-mono programme selection is not implemented".into()); }
        // Preserve a single metadata snapshot; do not erase mid-AU control changes.
        let mut current_downmix = None;
        let mut programme_downmix = None;
        for entry in &frames {
            let other = parse_bsi(&bytes[entry.offset..entry.offset+entry.header.frame_size])?;
            if entry.header.stream_type != StreamType::Dependent {
                if other.downmix != bsi.downmix || other.dialnorm != bsi.dialnorm || other.compr != bsi.compr {
                    return Err("intra-access-unit channel metadata changes require a metadata timeline".into());
                }
                if let Some(previous) = current_downmix {
                    if programme_downmix.is_some_and(|first| first != previous) {
                        return Err("changing dependent downmix metadata requires a metadata timeline".into());
                    }
                    programme_downmix = Some(previous);
                }
                current_downmix = Some(other.downmix);
            } else if other.downmix != DownmixMetadata::default() {
                let current = current_downmix.as_mut().ok_or("dependent metadata without a programme")?;
                if *current != DownmixMetadata::default() && *current != other.downmix {
                    return Err("conflicting dependent downmix metadata is not implemented".into());
                }
                *current = other.downmix;
            }
        }
        let downmix = current_downmix.ok_or("channel programme metadata missing")?;
        if programme_downmix.is_some_and(|first| first != downmix) {
            return Err("changing dependent downmix metadata requires a metadata timeline".into());
        }
        let policy = InternalBasePolicy::DynamicRange(DynamicRangeControl::Disabled);
        let (channels, locations, lfe, lfe_location) = if codec == 1 {
            let decoded = decode_audio_frame_pcm_with_policy(bytes, &self.dither, &mut self.ac3, policy)?;
            let locations = inspect_channel_locations(&bsi)?.into_iter().filter(|l| !matches!(l, ChannelLocation::Lfe(_))).collect();
            let calibration = DialnormState::new(DialnormMode::Default, bsi.dialnorm);
            let mut channels = decoded.channels; let mut lfe = decoded.lfe;
            for channel in &mut channels { calibration.apply_to_samples(channel); }
            if let Some(lfe) = lfe.as_mut() { calibration.apply_to_samples(lfe); }
            (channels, locations, lfe, bsi.lfe_on.then_some(ChannelLocation::Lfe(0)))
        } else {
            // Assemble admitted dependent channels too; I0 compatibility PCM is a different presentation.
            let decoded = self.core.decode_pcm_planes_with_policy(bytes, &frames, unit, &self.dither, policy)?.joc_input_pcm.with_dialnorm_applied();
            (decoded.channels, decoded.channel_locations, decoded.lfe, decoded.lfe_location)
        };
        if channels.len() != locations.len() || lfe.is_some()!=lfe_location.is_some() { return Err("channel location/PCM inventory mismatch".into()); }
        pcm[..1536*16].fill(0.0);
        let mut mask = 0;
        for (samples, location) in channels.iter().zip(locations).chain(lfe.iter().zip(lfe_location)) {
            let (index, bit) = lane(location)?;
            if mask & bit != 0 || samples.len() != 1536 { return Err("duplicate channel identity or PCM sample mismatch".into()); }
            mask |= bit;
            for (n, sample) in samples.iter().enumerate() {
                let value = *sample as f32;
                if !value.is_finite() { return Err("nonfinite channel PCM".into()); }
                pcm[n*16+index] = value;
            }
        }
        if mask == 0 { return Err("empty channel presentation".into()); }
        if self.topology.is_some_and(|t| t != (mask, codec as u8)) { return Err(Box::new(CodecEpoch)); }
        self.topology = Some((mask, codec as u8));
        let info = BedInfo { version: 1, samples: 1536, channels: mask.count_ones(), mask,
            first_sample: self.next_sample, metadata: BedMetadata { codec: codec as u8,
                acmod: bsi.audio_coding_mode, bsmod: bsi.bitstream_mode.unwrap_or(255),
                dialnorm: bsi.dialnorm, compr: bsi.compr.unwrap_or(255),
                downmix: downmix_codes(downmix), policy: 3 | if bsi.compr.is_some() {4}else{0} } };
        self.next_sample += 1536;
        Ok(info)
    }
}
fn report(error: *mut c_char, capacity: usize, message: &str) {
    if !error.is_null() && capacity > 0 { let n = message.len().min(capacity-1);
        unsafe {std::ptr::copy_nonoverlapping(message.as_ptr(),error.cast::<u8>(),n);*error.add(n)=0;} }
}
#[unsafe(no_mangle)] pub unsafe extern "C" fn sparc_dolby_stream_kind(data: *const u8, len: usize, error: *mut c_char, capacity: usize) -> i32 {
    if data.is_null() || len == 0 || len > 24568 { return -2; }
    match catch_unwind(AssertUnwindSafe(|| kind(unsafe {slice::from_raw_parts(data,len)}))) {
        Ok(Ok(k)) => k, Ok(Err(e)) => {report(error,capacity,&e.to_string());-1},
        Err(_) => {report(error,capacity,"Dolby classification panic");-1}
    }
}
#[unsafe(no_mangle)] pub extern "C" fn sparc_bed_create() -> *mut BedDecoder {
    catch_unwind(|| Box::into_raw(Box::new(BedDecoder::new()))).unwrap_or(std::ptr::null_mut())
}
#[unsafe(no_mangle)] pub unsafe extern "C" fn sparc_bed_destroy(p: *mut BedDecoder) {
    if !p.is_null() { unsafe {drop(Box::from_raw(p));} }
}
#[unsafe(no_mangle)] pub unsafe extern "C" fn sparc_bed_process(p: *mut BedDecoder, data: *const u8, len: usize,
    pcm: *mut f32, pcm_capacity: usize, info: *mut BedInfo, error: *mut c_char, error_capacity: usize) -> i32 {
    if p.is_null() || data.is_null() || len == 0 || len > 24568 || pcm.is_null() || pcm_capacity < 1536*16 || info.is_null() { return -2; }
    unsafe {*info = BedInfo::default();}
    let result = catch_unwind(AssertUnwindSafe(|| unsafe {(*p).decode(slice::from_raw_parts(data,len),slice::from_raw_parts_mut(pcm,pcm_capacity))}));
    match result {
        Ok(Ok(out)) => {unsafe {*info = out;}0},
        Ok(Err(e)) => {unsafe {(*p).failed=true;}report(error,error_capacity,&e.to_string());if e.is::<CodecEpoch>() {1}else{-1}},
        Err(_) => {unsafe {(*p).failed=true;}report(error,error_capacity,"channel decoder panic; stream muted");-1}
    }
}

#[cfg(test)] mod tests {
    use super::*;
    #[test] fn bed_abi_and_identity() {
        assert_eq!(std::mem::size_of::<BedMetadata>(),12);
        assert_eq!(std::mem::size_of::<BedInfo>(),40);
        assert_eq!(lane(ChannelLocation::Other(3)).unwrap(),(8,256));
        assert!(lane(ChannelLocation::Other(4)).is_err());
    }
    #[test] fn generated_non_joc_is_classified_and_mapped() {
        let bytes=include_bytes!("../../../../../../third_party/openjoc/crates/openjoc-eac3/tests/fixtures/coupling/acmod5.eac3");
        assert_eq!(kind(bytes).unwrap(),2);
        let mut decoder=BedDecoder::new(); let mut pcm=vec![0.0;1536*16];
        let info=decoder.decode(bytes,&mut pcm).unwrap();
        assert_eq!(info.mask,0x107); assert_eq!(info.channels,4);assert_eq!(info.metadata.codec,2);
        assert_eq!(info.first_sample,0);assert_eq!(decoder.decode(bytes,&mut pcm).unwrap().first_sample,1536);
    }
    #[test] fn ac3_channel_path_and_corruption_are_explicit() {
        let bytes=include_bytes!("../../../../../../tools/virtual_avr_input_smoke/fixtures/ac3-51-48k.ac3");
        assert_eq!(kind(bytes).unwrap(),1);
        let mut decoder=BedDecoder::new();let mut pcm=vec![0.0;1536*16];
        let info=decoder.decode(bytes,&mut pcm).unwrap();
        assert_eq!(info.mask,0x60f);assert_eq!(info.metadata.policy&3,3);
        let mut corrupt=bytes.to_vec();corrupt[20]^=1;
        assert!(kind(&corrupt).is_err());
    }
    #[test] fn dependent_channels_are_assembled_without_compatibility_fallback() {
        for bytes in [
            include_bytes!("../../../../../../tools/virtual_avr_input_smoke/fixtures/ddp-dependent-cs.eac3").as_slice(),
            include_bytes!("../../../../../../tools/virtual_avr_input_smoke/fixtures/ddp-short-dependent-cs.eac3").as_slice(),
        ] {
            let mut decoder=BedDecoder::new();let mut pcm=vec![0.0;1536*16];
            let info=decoder.decode(bytes,&mut pcm).unwrap();
            assert_eq!(info.mask,0x104);assert_eq!(info.channels,2);
            assert!(pcm.chunks_exact(16).any(|frame| frame[8]!=0.0));
        }
        let unsupported=include_bytes!("../../../../../../tools/virtual_avr_input_smoke/fixtures/ddp-unsupported-top.eac3");
        let mut decoder=BedDecoder::new();let mut pcm=vec![0.0;1536*16];
        assert!(decoder.decode(unsupported,&mut pcm).err().unwrap().to_string().contains("unimplemented channel identity Ts"));
    }
}
