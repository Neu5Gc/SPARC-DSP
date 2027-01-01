//! Strict OAMD-to-point-event adapter shared by the TrueHD receiver.
//! It does not apply JOC reconstruction or assume JOC's fixed 15-object layout.
use super::*;
use openjoc_oamd::{ContentDescription,ObjectAnchor,SpeakerLabel as OamdSpeaker};

fn events(raw:&[u8],base:u64,channels:usize,previous:TrimState)->Result<(Vec<Event>,TrimState)> {
    if !(2..=16).contains(&channels) {return Err("TrueHD object channel bound".into());}
    let (proof,_)=metadata::parse_proof(raw)?;let payload=proof.parsed();
    if payload.prefix.syntax_version!=0||payload.prefix.object_count as usize!=channels
        ||payload.prefix.alternate_object_data_present
        ||payload.prefix.content!= (ContentDescription::DynamicOnly{lfe_present:true}) {
        return Err("TrueHD point profile requires an exact LFE + dynamic-object binding".into());
    }
    let anchors=payload.prefix.object_anchors()?;
    if anchors.len()!=channels||anchors[0]!=ObjectAnchor::Speaker(OamdSpeaker::RcLfe)
        ||anchors[1..].iter().any(|a|*a!=ObjectAnchor::Dynamic) {return Err("TrueHD OAMD/PCM identities disagree".into());}
    validate_metadata_elements(&payload.elements)?;
    let trim=metadata::update_trim(payload,previous)?;
    let mut updates=metadata_updates_for_frame(payload,base,None)?;ordered_updates(&mut updates);
    if updates.len()>768 {return Err("TrueHD OAMD event bound".into());}
    let mut output=Vec::with_capacity(updates.len());
    for update in updates {
        let (point,lfe)=match update.position {
            Position::Room(p)=>(p,false),
            Position::Speaker(SpeakerLabel::RcLfe)=>(Position3{x:0.5,y:0.5,z:0.},true),
            _=>return Err("TrueHD requires unsupported speaker/ISF/screen/infinite-position rendering".into()),
        };
        let zones=update.zones.iter().enumerate().fold(0,|m,(i,z)|m|if *z==ZoneConstraint::Include{1<<i}else{0});
        if update.object_id as usize>=channels||lfe!=(update.object_id==0)||update.start_sample<base
            ||!point.x.is_finite()||!point.y.is_finite()||!point.z.is_finite()
            ||!(0.0..=1.0).contains(&point.x)||!(0.0..=1.0).contains(&point.y)||!(-1.0..=1.0).contains(&point.z)
            ||update.start_sample-base>65536||update.size.width!=0.||update.size.depth!=0.||update.size.height!=0.
            ||update.divergence!=0.||update.channel_lock||zones!=63 {
            return Err("TrueHD metadata needs extent/lock/zone rendering or exceeds its event clock/binding".into());
        }
        output.push(Event {sample:update.start_sample,source:update.object_id,ramp:update.ramp_duration.into(),
            flags:u32::from(update.active)|(u32::from(lfe)<<1),zone_mask:zones,x:point.x,y:point.y,z:point.z,
            gain:update.gain_db.map_or(0.,|g|10_f64.powf(g/20.)),priority:update.priority,..Event::default()});
    }
    Ok((output,trim))
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn sparc_truehd_metadata(data:*const u8,len:usize,base:u64,channels:u32,
    previous:*const TrimState,output:*mut Event,capacity:usize,count:*mut u32,next:*mut TrimState,error:*mut c_char,error_capacity:usize)->i32 {
    if data.is_null()||len==0||len>8190||previous.is_null()||output.is_null()||capacity<768||count.is_null()||next.is_null(){return -2;}
    unsafe{*count=0;}
    let result=catch_unwind(AssertUnwindSafe(||events(unsafe{slice::from_raw_parts(data,len)},base,channels as usize,unsafe{*previous})));
    let message=match result {
        Ok(Ok((events,trim)))=>{unsafe{std::ptr::copy_nonoverlapping(events.as_ptr(),output,events.len());*count=events.len() as u32;*next=trim;}return 0;},
        Ok(Err(e))=>e.to_string(),Err(_)=>"TrueHD OAMD panic contained".into(),
    };
    if !error.is_null()&&error_capacity>0 {let n=message.len().min(error_capacity-1);unsafe{std::ptr::copy_nonoverlapping(message.as_ptr(),error.cast(),n);*error.add(n)=0;}}
    -1
}
