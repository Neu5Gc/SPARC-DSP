//! SPARC receiver-thread adapter. Decoder PCM and OAMD retain one logical clock.
//! The seven EMDF deviation tuples follow OpenJOC (Apache-2.0), pinned in third_party.
use openjoc_eac3::*;
use openjoc_emdf::{JocValidationProfile,JocProfileField as F,JocProfileValue as V,JocProfileDeviation,JOC_PAYLOAD_ID,OAMD_PAYLOAD_ID};
use openjoc_oamd::{OamdDecoderConfig,OamdParseProfile,OamdElement};
use openjoc_scene::*;
use openjoc_joc::{ReconstructionOutputTimeline,AlignedReconstructionOutput};
use std::{collections::VecDeque,ffi::c_char,panic::{catch_unwind,AssertUnwindSafe},slice};
mod metadata;
mod bed;
mod truehd_metadata;
use metadata::TrimState;
type Result<T> = std::result::Result<T,Box<dyn std::error::Error>>;
#[derive(Debug)] struct CodecEpoch;
impl std::fmt::Display for CodecEpoch {fn fmt(&self,f:&mut std::fmt::Formatter<'_>)->std::fmt::Result{write!(f,"admitted JOC sequence/profile splice; restart at this access unit")}}
impl std::error::Error for CodecEpoch {}
const CHANNELS:usize=16; const SAMPLES:usize=1536; const EVENTS:usize=768;
#[repr(C)]
#[derive(Clone,Copy,Default)]
pub struct Event { pub sample:u64,pub source:u32,pub ramp:u32,pub flags:u32,pub zone_mask:u32,
 pub x:f64,pub y:f64,pub z:f64,pub gain:f64,pub width:f64,pub depth:f64,pub height:f64,pub divergence:f64,pub priority:f64 }
#[repr(C)]
#[derive(Clone,Copy,Default)]
pub struct Info {pub version:u32,pub samples:u32,pub channels:u32,pub events:u32,pub first_sample:u64,pub qmf_latency:u32,pub profile:u32,pub trim:TrimState}
struct Pending {frame:DecodedPayloadFrame,base:DecodedAccessUnitPcm,profile:u32,trim:TrimState}
pub struct Decoder {core:JocAccessUnitPcmDecoder,payload:Option<PayloadDecoder>,timeline:ReconstructionOutputTimeline,pending:VecDeque<Pending>,
 dither:Vec<f64>,frame:u64,profile:Option<u32>,trim:TrimState,failed:bool}
fn deviations_match(d:&[JocProfileDeviation])->bool {
 let expected=[(OAMD_PAYLOAD_ID,F::CodecDataPresent,V::Bool(false),V::Bool(true)),
 (OAMD_PAYLOAD_ID,F::PayloadFrameAligned,V::Bool(false),V::Bool(true)),
 (OAMD_PAYLOAD_ID,F::CreateDuplicate,V::Absent,V::Bool(false)),(OAMD_PAYLOAD_ID,F::RemoveDuplicate,V::Absent,V::Bool(false)),
 (OAMD_PAYLOAD_ID,F::Priority,V::Absent,V::Unsigned(0)),(OAMD_PAYLOAD_ID,F::ProcessingAllowed,V::Absent,V::Unsigned(0)),
 (JOC_PAYLOAD_ID,F::CodecDataPresent,V::Bool(false),V::Bool(true))];
 d.len()==expected.len() && expected.iter().all(|e|d.iter().filter(|a|(a.payload_id,a.field,a.actual,a.expected_by_etsi)==*e).count()==1)
}
fn point_metadata_supported(e:&OamdElement)->bool {
 match e {
  OamdElement::Objects(o)=>o.objects.iter().flatten().all(|u|u.additional_table_data.is_none()),
  OamdElement::Trim(_)|OamdElement::HomeTrim(_)|OamdElement::Extended(_)=>true,
  _=>false
 }
}
fn validate_metadata_elements(elements:&[openjoc_oamd::OamdElementMetadata])->Result<()> {
 let mut have_objects=false;let mut extended=false;
 for e in elements {
  if !point_metadata_supported(&e.element){return Err("OAMD contains unimplemented additional/unknown data; metadata was not discarded".into());}
  match e.element {
   OamdElement::Objects(_)=>{have_objects=true;extended=false;}
   OamdElement::Extended(_)=>{
    if !have_objects||extended{return Err("multiple/unbound extended object elements require explicit composition".into());}
    extended=true;
   }
   _=>{}
  }
 }
 Ok(())
}
fn ordered_updates(updates:&mut [MetadataUpdate]) {updates.sort_by_key(|e|e.start_sample);}
fn object_bindings(binding:&DecodedJocBindingProfile,rows:usize)->Result<Vec<BoundDecodedJocObject>> {
 let objects=binding.bind_decoded_objects()?;
 if objects.len()!=15 || rows!=15 {return Err("object PCM capacity/mapping mismatch".into());}
 Ok(objects)
}
impl Decoder {
 fn new()->Self {
  let mut seed=0x6d2b79f5_u32;
  let dither=(0..32768).map(|_|{seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;(f64::from(seed)/f64::from(u32::MAX)-0.5)*0.5}).collect();
  Self{core:JocAccessUnitPcmDecoder::new(),payload:Some(PayloadDecoder::streaming(PayloadDecoderConfig{reference_screen:None,oamd:OamdDecoderConfig::default()})),
   timeline:ReconstructionOutputTimeline::new(),pending:VecDeque::new(),dither,frame:0,profile:None,trim:TrimState::default(),failed:false}
 }
 fn push(&mut self,bytes:&[u8])->Result<Vec<AlignedReconstructionOutput>> {
  if self.failed{return Err("decoder requires reset after failure".into());}
  let frames=index_syncframes(bytes)?;let units=group_access_units(&frames)?;
  if units.len()!=1 || units[0].samples!=1536 || units[0].sample_rate!=48000 || units[0].frame_count!=frames.len(){return Err("expected one complete48k/1536-sample access unit".into());}
  let unit=units[0];let last=frames.last().ok_or("empty syncframes")?;
  if last.offset+last.header.frame_size!=bytes.len(){return Err("trailing access-unit bytes".into());}
  let parsed=parse_joc_access_unit(bytes,&frames,unit)?.ok_or("DD+ has no JOC metadata; not an object stream")?;
  let (metadata,profile)=match validate_joc_access_unit(&parsed,JocValidationProfile::EtsiStrict) {
   Ok(m)=>(m,1),
   Err(_)=>{let m=validate_joc_access_unit(&parsed,JocValidationProfile::ObservedVendorCompat)?;
    if !deviations_match(&m.deviations){return Err("unrecognized EMDF compatibility deviation".into());}
    (m,2)}
  };
  let (proof,oamd_profile)=metadata::parse_proof(&metadata.oamd)?;
  validate_metadata_elements(&proof.parsed().elements)?;
  let trim=metadata::update_trim(proof.parsed(),self.trim)?;
  let pcm=self.core.decode_pcm_planes_with_policy(bytes,&frames,unit,&self.dither,InternalBasePolicy::DynamicRange(DynamicRangeControl::Disabled))?;
  pcm.joc_input_pcm.validate_joc_topology()?;
  let frame=self.payload.as_mut().ok_or("push after drain")?.decode_frame_with_profile_and_binding_profile_and_oamd_proof_to_frame(JocFrameInput{
   sample_rate:48000,downmix_pcm:&pcm.joc_input_pcm.channels,base_lfe_pcm:pcm.compatibility_pcm.lfe.as_deref(),joc_payload:&metadata.joc,oamd_payload:&metadata.oamd,frame_index:self.frame
  },oamd_profile,BindingCodecProfile::EAc3JocHomeTrim,Some(proof))?;
  pcm.joc_input_pcm.validate_joc_downmix_topology(frame.joc.header.downmix_index)?;
  frame.admitted_decoded_joc_binding().ok_or("unadmitted JOC/OAMD object relationship")?;
  if self.frame>0 && (frame.decoded.state_reset || self.profile.is_some_and(|p|p!=profile)){return Err(Box::new(CodecEpoch));}
  if self.pending.len()>=2{return Err("reconstruction pending bound exceeded".into());}
  let aligned=self.timeline.push_frame(frame.frame_index,48000,frame.sample_range.start_sample,frame.sample_range.end_sample,
   &pcm.joc_input_pcm.channels,&frame.decoded.reconstruction_basis,pcm.compatibility_pcm.lfe.as_deref(),false)?;
  self.trim=trim;
  self.pending.push_back(Pending{frame,base:pcm.joc_input_pcm,profile:if oamd_profile==OamdParseProfile::HomeCinemaTrim{3}else{profile},trim});self.frame+=1;self.profile=Some(profile);
  Ok(aligned)
 }
 fn finish(&mut self)->Result<Vec<AlignedReconstructionOutput>> {
  if self.failed{return Err("decoder requires reset after failure".into());}
  if self.frame==0 {self.payload.take();return Ok(Vec::new());}
  let (_,tail)=self.payload.take().ok_or("already drained")?.finish_streaming_with_reconstruction_tail()?;
  Ok(self.timeline.finish(&tail)?)
 }
 fn output(&mut self,aligned:Vec<AlignedReconstructionOutput>,pcm:&mut [f32],events:&mut [Event])->Result<Info> {
  if aligned.len()>1{return Err("more than one1536-sample output block".into());}
  let Some(a)=aligned.into_iter().next() else{return Ok(Info{version:2,..Info::default()});};
  let pending=self.pending.pop_front().ok_or("missing aligned metadata")?;
  if a.frame_index!=pending.frame.frame_index || a.timeline.logical_start_sample!=pending.frame.sample_range.start_sample {return Err("metadata/PCM clock mismatch".into());}
  let mut updates=metadata_updates_for_frame(&pending.frame.oamd,a.timeline.logical_start_sample,None)?;
  // Separate Objects elements may overlap in time. Preserve element/block order
  // at equal timestamps, as upstream bridge_control does, before crossing C ABI.
  ordered_updates(&mut updates);
  // Admission establishes the typed PCM mapping independently of whether this
  // frame contains fresh metadata. The C++ timeline retains prior object state.
  let objects=object_bindings(pending.frame.admitted_decoded_joc_binding().ok_or("unadmitted binding")?,a.reconstruction_basis.rows.len())?;
  if updates.len()>EVENTS{return Err("metadata capacity exceeded".into());}
  let mut planes=a.reconstruction_basis.rows.clone();let mut lfe=a.lfe_pcm.ok_or("missing LFE")?;
  if lfe.len()!=SAMPLES || planes.iter().any(|p|p.len()!=SAMPLES){return Err("aligned PCM count mismatch".into());}
  pending.base.apply_dialnorm_to_samples(&mut lfe);
  for row in &mut planes {pending.base.apply_dialnorm_to_samples(row);}
  for n in 0..SAMPLES {pcm[n*CHANNELS]=lfe[n] as f32;for obj in &objects {pcm[n*CHANNELS+obj.oamd_total_index.0]=planes[obj.reconstruction_row.0][n] as f32;}}
  if pcm[..SAMPLES*CHANNELS].iter().any(|v|!v.is_finite()){return Err("nonfinite object PCM".into());}
  for (i,e) in updates.iter().enumerate() {
   let (pos,is_lfe)=match e.position {Position::Room(p)=>(p,false),Position::Speaker(SpeakerLabel::RcLfe)=>(Position3{x:0.5,y:0.5,z:0.0},true),_=>return Err("unsupported position anchor; not approximated".into())};
   if e.object_id>=16 || (is_lfe!=(e.object_id==0)) || e.start_sample<a.timeline.logical_start_sample || e.start_sample>=a.timeline.logical_end_sample{return Err("invalid object identity or event clock".into());}
   let zone_mask=e.zones.iter().enumerate().fold(0,|mask,(i,z)|mask|if *z==ZoneConstraint::Include{1<<i}else{0});
   // Work B's current point-source renderer must not silently drop richer semantics.
   if e.size.width!=0.0||e.size.depth!=0.0||e.size.height!=0.0||e.divergence!=0.0||e.channel_lock||zone_mask!=63{return Err("Work B requires extent/lock/zone rendering support for this stream".into());}
   events[i]=Event{sample:e.start_sample,source:e.object_id,ramp:u32::from(e.ramp_duration),flags:u32::from(e.active)|(u32::from(is_lfe)<<1),zone_mask,
    x:pos.x,y:pos.y,z:pos.z,gain:e.gain_db.map_or(0.0,|g|10_f64.powf(g/20.0)),width:e.size.width,depth:e.size.depth,height:e.size.height,divergence:e.divergence,priority:e.priority};
  }
  Ok(Info{version:2,samples:SAMPLES as u32,channels:CHANNELS as u32,events:updates.len() as u32,first_sample:a.timeline.logical_start_sample,qmf_latency:a.timeline.qmf_latency_samples as u32,profile:pending.profile,trim:pending.trim})
 }
}
// Only this bounded C ABI is unsafe. No unwind crosses C++ and no OS/device calls occur.
#[unsafe(no_mangle)] pub extern "C" fn sparc_joc_create()->*mut Decoder {catch_unwind(||Box::into_raw(Box::new(Decoder::new()))).unwrap_or(std::ptr::null_mut())}
#[unsafe(no_mangle)] pub unsafe extern "C" fn sparc_joc_destroy(p:*mut Decoder){if !p.is_null(){unsafe{drop(Box::from_raw(p));}}}
#[unsafe(no_mangle)] pub unsafe extern "C" fn sparc_joc_process(p:*mut Decoder,data:*const u8,len:usize,pcm:*mut f32,pcm_capacity:usize,events:*mut Event,event_capacity:usize,info:*mut Info,error:*mut c_char,error_capacity:usize)->i32 {
 if p.is_null()||pcm.is_null()||events.is_null()||info.is_null()||pcm_capacity<SAMPLES*CHANNELS||event_capacity<EVENTS||len>24568||(len>0&&data.is_null()){return -2;}
 unsafe{*info=Info::default();}
 let outcome=catch_unwind(AssertUnwindSafe(||->Result<()> {let d=unsafe{&mut *p};let aligned=if len==0{d.finish()?}else{d.push(unsafe{slice::from_raw_parts(data,len)})?};
  let out=d.output(aligned,unsafe{slice::from_raw_parts_mut(pcm,pcm_capacity)},unsafe{slice::from_raw_parts_mut(events,event_capacity)})?;unsafe{*info=out;}Ok(())}));
 let (message,code)=match outcome {Ok(Ok(()))=>return 0,Ok(Err(e))=>{let code=if e.is::<CodecEpoch>(){1}else{-1};(e.to_string(),code)},Err(_)=>("object decoder panic; stream muted".to_owned(),-1)};
 unsafe{(*p).failed=true;}
 if !error.is_null()&&error_capacity>0 {let b=message.as_bytes();let n=b.len().min(error_capacity-1);unsafe{std::ptr::copy_nonoverlapping(b.as_ptr(),error.cast::<u8>(),n);*error.add(n)=0;}}
 code
}
#[cfg(test)] mod tests {use super::*;
 #[test] fn rejects_unknown_compatibility(){assert!(!deviations_match(&[]));let d=[JocProfileDeviation{payload_id:11,field:F::CodecDataPresent,actual:V::Bool(false),expected_by_etsi:V::Bool(true)}];assert!(!deviations_match(&d));}
 #[test] fn malformed_is_terminal(){
  let d=sparc_joc_create();assert!(!d.is_null());
  let mut pcm=vec![0.;SAMPLES*CHANNELS];let mut events=vec![Event::default();EVENTS];let mut info=Info::default();let mut error=[0_i8;256];
  let bad=[0_u8;2];
  unsafe {
   assert_eq!(sparc_joc_process(d,bad.as_ptr(),bad.len(),pcm.as_mut_ptr(),pcm.len(),events.as_mut_ptr(),events.len(),&mut info,error.as_mut_ptr(),error.len()),-1);
   assert!((*d).failed);
   assert_eq!(sparc_joc_process(d,std::ptr::null(),0,pcm.as_mut_ptr(),pcm.len(),events.as_mut_ptr(),events.len(),&mut info,error.as_mut_ptr(),error.len()),-1);
   assert_eq!(std::ffi::CStr::from_ptr(error.as_ptr()).to_str().unwrap(),"decoder requires reset after failure");
   sparc_joc_destroy(d);
  }
 }
 #[test] fn rejects_opaque_object_table(){
  use openjoc_oamd::{ObjectUpdate,ObjectElement,ObjectBasicInfo,ObjectRenderInfo,MetadataTiming};
  let mut update=ObjectUpdate{active:true,basic:ObjectBasicInfo::DEFAULT,render:ObjectRenderInfo::DEFAULT,additional_table_data:None};
  let element=|u|OamdElement::Objects(ObjectElement{timing:MetadataTiming{sample_offset:0,blocks:vec![]},objects:vec![vec![u]],consumed_bits:0});
  assert!(point_metadata_supported(&element(update.clone())));
  update.additional_table_data=Some(vec![1,2,3]);assert!(!point_metadata_supported(&element(update)));
 }
 #[test] fn duplicate_extensions_are_not_silently_composed(){
  use openjoc_oamd::{OamdElementMetadata,ObjectElement,MetadataTiming,ExtendedObjectElement};
  let object=OamdElementMetadata{id:1,alternate_data_id:None,discard_unknown:false,
   element:OamdElement::Objects(ObjectElement{timing:MetadataTiming{sample_offset:0,blocks:vec![]},objects:vec![],consumed_bits:0})};
  let extension=OamdElementMetadata{id:5,alternate_data_id:None,discard_unknown:false,
   element:OamdElement::Extended(ExtendedObjectElement{divergence:None,extended_precision:None,consumed_bits:0})};
  assert!(validate_metadata_elements(&[object.clone(),extension.clone()]).is_ok());
  assert!(validate_metadata_elements(&[extension.clone()]).is_err());
  assert!(validate_metadata_elements(&[object.clone(),extension.clone(),extension.clone()]).is_err());
  assert!(validate_metadata_elements(&[object.clone(),extension.clone(),object,extension]).is_ok());
 }
 #[test] fn element_events_keep_stable_time_order(){
  let event=|sample,id|MetadataUpdate{object_id:id,start_sample:sample,ramp_duration:64,active:true,position:Position::Room(Position3{x:0.5,y:0.,z:0.}),
   size:Extent3{width:0.,depth:0.,height:0.},priority:0.,gain_db:Some(0.),channel_lock:false,zones:[ZoneConstraint::Include;6],divergence:0.,trim_disabled:false};
  let mut updates=vec![event(0,1),event(512,1),event(0,2),event(256,2),event(512,3)];
  ordered_updates(&mut updates);
  assert_eq!(updates.iter().map(|e|(e.start_sample,e.object_id)).collect::<Vec<_>>(),vec![(0,1),(0,2),(256,2),(512,1),(512,3)]);
 }
 #[test] fn binding_does_not_require_fresh_metadata(){
  let mut classes=vec![OamdBindingObjectClass::BaseLfe];classes.extend(vec![OamdBindingObjectClass::Dynamic;15]);
  let profile=admit_decoded_joc_binding(&DecodedJocBindingFacts::new(BindingCodecProfile::EAc3JocObservedOrdinary,15,15,classes)).unwrap();
  for _ in 0..2 {let objects=object_bindings(&profile,15).unwrap();for (i,o) in objects.iter().enumerate(){assert_eq!(o.reconstruction_row.0,i);assert_eq!(o.oamd_total_index.0,i+1);}}
  assert!(object_bindings(&profile,14).is_err());
 }
}
