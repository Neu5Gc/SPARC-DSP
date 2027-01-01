//! Native presentation 3 PCM and bounded raw OAMD, separate from reference ABI.
use super::*;
#[repr(C)]
#[derive(Clone,Copy,Default,Debug)]
pub struct Packet {pub offset:u32,pub length:u32,pub sample_offset:u32,pub reserved:u32}
#[repr(C)]
#[derive(Clone,Copy,Default,Debug)]
pub struct AtmosInfo {pub base:Info,pub extra:[u8;16],pub packets:u32,pub bytes:u32,pub hmac_unverified:u32,pub reserved:u32}
struct Atmos {
    parser:Parser,decoder:Decoder,sync:Option<MajorSyncInfo>,sequence:u64,samples:u64,failed:bool,observed8:bool,
}
fn codec_data_tag(code:Option<u8>,observed8:bool)->Result<u32>{
    if code.is_some_and(|value|value!=0&&!(observed8&&value==8)){
        return Err(format!("unsupported TrueHD codec-data {code:?}; explicit observed-profile diagnostics required"));
    }
    Ok(code.map_or(0,|value|0x100+u32::from(value)))
}
impl Atmos {
    fn new(observed8:bool)->Self {
        let mut parser=Parser::default();let mut decoder=Decoder::default();
        parser.set_fail_level(log::Level::Warn);decoder.set_fail_level(log::Level::Warn);parser.set_required_presentations(&[true;4]);
        Self{parser,decoder,sync:None,sequence:0,samples:0,failed:false,observed8}
    }
    fn process(&mut self,bytes:&[u8])->Result<(AtmosInfo,[[i32;16];160],Vec<Packet>,Vec<u8>)>{
        if self.failed{return Err("TrueHD Atmos state is poisoned; restart required".into());}
        if bytes.len()<8||bytes.len()>8190||((u16::from_be_bytes([bytes[0],bytes[1]])&0xfff) as usize)*2!=bytes.len(){return Err("expected one complete TrueHD Atmos AU".into());}
        let frame=Frame{timestamp:None,data:bytes.into(),index:self.sequence,offset:0};
        let unit=self.parser.parse(&frame).map_err(|e|format!("TrueHD Atmos parse: {e}"))?;
        if let Some(sync)=&unit.major_sync_info{self.sync=Some(sync.clone());}
        let sync=self.sync.as_ref().ok_or("TrueHD Atmos major sync required")?;
        let programme=programme_snapshot(sync,true)?;
        let map=PresentationMap::for_format_sync(sync.format_sync,sync.substream_info,sync.extended_substream_info);
        if map.max_independent_presentation()!=Some(3)||map.presentation_type_by_index(3)!=PresentationType::Independent{return Err("TrueHD Atmos requires actual independent presentation 3; no fallback".into());}
        let extra=sync.channel_meaning.extra_channel_meaning().ok_or("missing TrueHD Atmos channel meaning")?;
        if !extra.dyn_object_only||!extra.lfe_present||extra.sixteench_dialogue_norm==0||extra.sixteench_dialogue_norm>31 {
            return Err("TrueHD Atmos profile requires explicit LFE + dynamic objects and dialnorm1..31; mixed bed/ISF requires a separate binding".into());
        }
        let mut info=AtmosInfo::default();let mut packets=Vec::new();let mut raw=Vec::new();
        info.extra=[extra.extra_channel_meaning_length,extra.sixteench_dialogue_norm,extra.sixteench_mix_level,extra.sixteench_channel_count,
            u8::from(extra.dyn_object_only),u8::from(extra.lfe_present),extra.sixteench_content_description,u8::from(extra.chan_distribute),
            u8::from(extra.lfe_only),extra.sixteench_isf,extra.sixteench_dynamic_object_count,0,
            extra.sixteench_channel_assignment as u8,(extra.sixteench_channel_assignment>>8) as u8,0,0];
        if let Some(data)=&unit.extra_data {
            if data.payload.is_some(){return Err("opaque TrueHD auxiliary data is not admitted".into());}
            if let Some(evo)=&data.evo_frame {
                if evo.evo_version!=0||evo.key_id!=0||evo.evo_protection.protection_length_secondary!=0{return Err("unsupported TrueHD Evolution version/key/secondary protection".into());}
                info.hmac_unverified=u32::from(evo.evo_protection.protection_length_primary!=0);
                for payload in &evo.evo_payloads {
                    let config=&payload.evo_payload_config;
                    if payload.evo_payload_id!=11||packets.len()>=8||raw.len()+payload.evo_payload_byte.len()>8190
                        ||config.groupid.is_some()||config.duration.is_some()
                        ||config.create_duplicate==Some(true)||config.remove_duplicate==Some(true)
                        ||config.priority.is_some_and(|p|p!=0)||config.proc_allowed.is_some_and(|p|p!=0) {
                        return Err("unsupported TrueHD Evolution payload controls; metadata was not discarded".into());
                    }
                    let codec_data=codec_data_tag(config.codedcdata,self.observed8)?;
                    let sample_offset=config.smploffst.unwrap_or(0);
                    if sample_offset>65536{return Err("TrueHD metadata lookahead bound exceeded".into());}
                    packets.push(Packet{offset:raw.len() as u32,length:payload.evo_payload_byte.len() as u32,sample_offset,reserved:codec_data});
                    raw.extend_from_slice(&payload.evo_payload_byte);
                }
            }
        }
        let mut output=self.decoder.decode_presentations(&unit,&[false,false,false,true]).map_err(|e|format!("TrueHD Atmos decode: {e}"))?;
        let out=output[3].take().ok_or("TrueHD Atmos decoder did not return presentation3")?;
        if out.sampling_frequency!=48000||out.sample_length==0||out.sample_length>160||!(2..=16).contains(&out.channel_count)
            ||out.channel_labels!=vec![ChannelLabel::LFE]||usize::from(extra.sixteench_channel_count)+1!=out.channel_count {return Err("unsupported TrueHD Atmos source rate or PCM/LFE inventory".into());}
        let mut pcm=[[0;16];160];
        for n in 0..out.sample_length {for ch in 0..out.channel_count {let v=out.pcm_data[n][ch];if !(-8388608..=8388607).contains(&v){return Err("TrueHD Atmos PCM exceeds24bit".into());}pcm[n][ch]=v;}}
        info.base=Info{version:1,samples:out.sample_length as u32,rate:out.sampling_frequency,channels:out.channel_count as u32,
            first_sample:self.samples,sequence:self.sequence,input_timing:unit.input_timing.into(),presentation:3,duplicate:out.is_duplicate.into(),
            boundary:u32::from(unit.has_valid_branch)|(u32::from(unit.has_invalid_branch)<<1)|(u32::from(out.substream_info_changed)<<2),programme,..Default::default()};
        info.base.labels[0]=4;info.packets=packets.len() as u32;info.bytes=raw.len() as u32;
        self.sequence=self.sequence.checked_add(1).ok_or("TrueHD Atmos sequence overflow")?;
        if !out.is_duplicate{self.samples=self.samples.checked_add(out.sample_length as u64).ok_or("TrueHD Atmos clock overflow")?;}
        Ok((info,pcm,packets,raw))
    }
}
#[unsafe(no_mangle)] pub extern "C" fn sparc_truehd_atmos_create(policy:u32)->*mut std::ffi::c_void {
    if policy>1{return std::ptr::null_mut();}
    catch_unwind(||Box::into_raw(Box::new(Atmos::new(policy==1))).cast()).unwrap_or(std::ptr::null_mut())
}
#[unsafe(no_mangle)] pub unsafe extern "C" fn sparc_truehd_atmos_destroy(state:*mut std::ffi::c_void){if !state.is_null(){unsafe{drop(Box::from_raw(state.cast::<Atmos>()));}}}
#[unsafe(no_mangle)] pub unsafe extern "C" fn sparc_truehd_atmos_process(state:*mut std::ffi::c_void,data:*const u8,length:usize,
    pcm:*mut i32,pcm_capacity:usize,packets:*mut Packet,packet_capacity:usize,raw:*mut u8,raw_capacity:usize,info:*mut AtmosInfo,error:*mut c_char,error_capacity:usize)->i32 {
    if state.is_null()||data.is_null()||pcm.is_null()||packets.is_null()||raw.is_null()||info.is_null()
        ||pcm_capacity<2560||packet_capacity<8||raw_capacity<8190||!(8..=8190).contains(&length){return -2;}
    unsafe{*info=AtmosInfo::default();std::ptr::write_bytes(pcm,0,2560);}
    let state=unsafe{&mut*state.cast::<Atmos>()};
    let result=catch_unwind(AssertUnwindSafe(||state.process(unsafe{slice::from_raw_parts(data,length)})));
    let message=match result {
        Ok(Ok((result,output,entries,bytes)))=>{unsafe{*info=result;std::ptr::copy_nonoverlapping(output.as_ptr().cast::<i32>(),pcm,2560);
            std::ptr::copy_nonoverlapping(entries.as_ptr(),packets,entries.len());std::ptr::copy_nonoverlapping(bytes.as_ptr(),raw,bytes.len());}return 0;},
        Ok(Err(e))=>e,Err(_)=>"TrueHD Atmos panic contained; reset required".into(),
    };state.failed=true;unsafe{error_text(error,error_capacity,&message);} -1
}
#[cfg(test)] mod tests {use super::*;
    #[test] fn codec_data_profiles_preserve_presence_and_refuse_unknown_codes(){
        assert_eq!(codec_data_tag(None,false).unwrap(),0);
        assert_eq!(codec_data_tag(Some(0),false).unwrap(),0x100);
        for value in 0..=255u8{
            assert_eq!(codec_data_tag(Some(value),false).is_ok(),value==0);
            assert_eq!(codec_data_tag(Some(value),true).is_ok(),value==0||value==8);
        }
        assert_eq!(codec_data_tag(Some(8),true).unwrap(),0x108);
        assert!(sparc_truehd_atmos_create(2).is_null());
    }
    #[test] fn atmosphere_abi(){assert_eq!(std::mem::size_of::<AtmosInfo>(),176);assert_eq!(std::mem::size_of::<Packet>(),16);}
    #[test] fn no_stereo_presentation_fallback(){let mut state=Atmos::new(false);assert!(state.process(&truehd::process::EXAMPLE_DATA[16..100]).unwrap_err().contains("presentation 3"));}
}
