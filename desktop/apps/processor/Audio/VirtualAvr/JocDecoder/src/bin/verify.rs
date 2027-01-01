use sparc_joc::*;
use openjoc_eac3::{index_syncframes,group_access_units};
use std::{fs,io::Write,time::Instant};
fn main()->Result<(),Box<dyn std::error::Error>> {
 let bytes=fs::read(std::env::args().nth(1).ok_or("need.ec3")?)?;let frames=index_syncframes(&bytes)?;let units=group_access_units(&frames)?;
 let d=sparc_joc_create();assert!(!d.is_null());let mut pcm=vec![0_f32;1536*16];let mut events=vec![Event::default();768];let mut error=[0_i8;512];let mut total=0_u64;let mut count=0;let mut max_ms=0.0_f64;let mut nonzero=[0_u64;16];let begin=Instant::now();
 let mut out=std::env::args().nth(2).map(fs::File::create).transpose()?;
 for i in 0..=units.len() {let data=if i<units.len(){let u=units[i];let first=frames[u.first_frame].offset;let last=frames[u.first_frame+u.frame_count-1];&bytes[first..last.offset+last.header.frame_size]}else{&[]};
 let mut info=Info::default();let start=Instant::now();let status=unsafe{sparc_joc_process(d,data.as_ptr(),data.len(),pcm.as_mut_ptr(),pcm.len(),events.as_mut_ptr(),events.len(),&mut info,error.as_mut_ptr(),error.len())};max_ms=max_ms.max(start.elapsed().as_secs_f64()*1000.);
 if status!=0 {let msg=unsafe{std::ffi::CStr::from_ptr(error.as_ptr())};unsafe{sparc_joc_destroy(d)};return Err(format!("unit{i}:{}",msg.to_string_lossy()).into());}
 if info.samples>0 {assert_eq!(info.version,2);assert_eq!(info.first_sample,total);assert_eq!(info.channels,16);assert!(info.events as usize<=events.len());
 for e in &events[..info.events as usize] {assert!(e.sample>=total&&e.sample<total+info.samples as u64);assert!(e.source<16);}
 for f in pcm[..info.samples as usize*16].chunks_exact(16){for ch in 0..16{assert!(f[ch].is_finite());if f[ch].abs()>1e-8{nonzero[ch]+=1;}}}
 if let Some(out)=out.as_mut(){for f in &pcm[..info.samples as usize*16]{out.write_all(&f.to_le_bytes())?;}}
 if count==0 {println!("first=0 channels={} metadata={} qmf_latency={} profile={} trim={:?}",info.channels,info.events,info.qmf_latency,info.profile,info.trim);}
 total+=info.samples as u64;count+=1;}}
 unsafe{sparc_joc_destroy(d)};assert_eq!(total,units.len() as u64*1536);
 println!("PASS complete_units={} decoded_frames={} objects=15 lfe=1 elapsed_ms={} max_unit_ms={:.3} nonzero={:?}",count,total,begin.elapsed().as_millis(),max_ms,nonzero);Ok(())}
