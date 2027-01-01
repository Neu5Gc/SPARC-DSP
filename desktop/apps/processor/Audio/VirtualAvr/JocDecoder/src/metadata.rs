//! Bounded renderer-independent metadata snapshot. Parsing never selects the
//! user's rendering target. The same snapshot travels with aligned object PCM.
use openjoc_oamd::*;
use super::Result;

#[repr(C)]
#[derive(Clone,Copy,Default,Debug,PartialEq)]
pub struct TrimConfig { pub mode:u8,pub presence:u8,pub codes:[u8;5],pub reserved:u8 }
#[repr(C)]
#[derive(Clone,Copy,Default,Debug,PartialEq)]
pub struct TrimState {
    /// 0 no element yet, 1 ETSI tables, 2 home downmix/trim tables.
    pub wire:u32,pub warp:u32,pub global:u32,pub disabled_objects:u32,
    pub configs:[TrimConfig;9],
}

fn disable_mask(disabled:&[bool])->Result<u32> {
    if disabled.len()>16 {return Err("trim object count exceeds admitted PCM topology".into());}
    Ok(disabled.iter().enumerate().fold(0,|mask,(i,x)|mask|if *x {1<<i}else{0}))
}
fn etsi_code(field:usize,value:f64)->Result<u8> {
    let max=if field<3 {16}else{32};
    for code in 0..max {
        let decoded=match field {
            0=>decode_trim_centre(code),1|2=>decode_trim_surround_or_height(code),
            _=>decode_y_balance(code>>4,code&15),
        };
        if decoded==Ok(value) {return Ok(code);}
    }
    Err("unrepresentable decoded trim control".into())
}
pub fn update_trim(payload:&OamdPayload,previous:TrimState)->Result<TrimState> {
    let mut state=previous;let mut count=0;
    for element in &payload.elements {
        match &element.element {
            OamdElement::Trim(t)=>{
                count+=1;
                state=TrimState{wire:1,warp:match t.warp_mode{WarpMode::None=>0,WarpMode::DoubleY=>1},
                    disabled_objects:disable_mask(&t.disable_trim_per_object)?,..TrimState::default()};
                match &t.global_trim {
                    GlobalTrim::Default=>{},GlobalTrim::Disabled=>state.global=1,
                    GlobalTrim::Custom(configs)=>{
                        if configs.len()!=9 {return Err("expected nine trim configurations".into());}
                        state.global=2;
                        for (to,from) in state.configs.iter_mut().zip(configs) {
                            match from {
                                TrimConfiguration::Default=>{},TrimConfiguration::Disabled=>to.mode=1,
                                TrimConfiguration::Custom(c)=>{
                                    to.mode=2;
                                    for (i,v) in [c.centre_db,c.surround_db,c.height_db,c.top_bottom_y_balance,c.listener_y_balance].iter().enumerate(){
                                        if let Some(value)=v {to.presence|=1<<i;to.codes[i]=etsi_code(i,*value)?;}
                                    }
                                }
                            }
                        }
                    }
                }
            }
            OamdElement::HomeTrim(t)=>{
                count+=1;state=TrimState{wire:2,warp:t.downmix as u32,global:u32::from(t.global_mode),
                    disabled_objects:disable_mask(&t.disable_trim_per_object)?,..TrimState::default()};
                for (to,from) in state.configs.iter_mut().zip(t.configurations){
                    to.mode=from.mode;
                    for (i,code) in from.codes.iter().enumerate(){if let Some(code)=code{to.presence|=1<<i;to.codes[i]=*code;}}
                }
            }
            _=>{}
        }
    }
    // Multiple alternative trim elements need explicit target selection, never
    // silently overwrite one with the last element in a frame.
    if count>1 {return Err("multiple trim elements require explicit alternative selection".into());}
    Ok(state)
}

pub fn parse_proof(raw:&[u8])->Result<(ParsedOamdProof,OamdParseProfile)> {
    let config=OamdDecoderConfig::default();
    match ParsedOamdProof::parse_with_config(raw,config) {
        Ok(proof)=>{
            let trim=update_trim(proof.parsed(),TrimState::default())?;
            // Raw 0/1 alone cannot identify the older -16 versus newer -15 dB
            // table. Earlier frames cannot prove this frame's table version.
            if trim.configs.iter().any(|c|(0..3).any(|i|c.presence&(1<<i)!=0 && c.codes[i]==14)) {
                return Err("ambiguous OAMD trim code14 table (-16/-15 dB); no table version signalled".into());
            }
            Ok((proof,OamdParseProfile::EtsiStrict))
        },
        // Only a checked, identifiable downmix code selects this representation.
        // Truncation/reserved controls/unknown elements never trigger fallback.
        Err(OamdError::ReservedWarpMode{code:2|3})=>
            Ok((ParsedOamdProof::parse_with_profile(raw,config,OamdParseProfile::HomeCinemaTrim,11)?,OamdParseProfile::HomeCinemaTrim)),
        Err(error)=>Err(error.into()),
    }
}

#[cfg(test)] mod tests {
    use super::*;
    fn fixture(warp:u8,centre:u8)->Vec<u8>{
        fn push(b:&mut Vec<bool>,v:u32,n:u8){for i in (0..n).rev(){b.push(v&(1<<i)!=0);}}
        let mut body=Vec::new();push(&mut body,0,1);push(&mut body,u32::from(warp),2);
        push(&mut body,0,2);push(&mut body,2,2);push(&mut body,0,2);push(&mut body,1,5);
        push(&mut body,u32::from(centre),4);for _ in 0..8{push(&mut body,1,1);}
        push(&mut body,1,1);push(&mut body,0x8002,16); // explicit object disable bits
        while body.len()%8!=0{body.push(false);}
        let mut bits=Vec::new();push(&mut bits,0,2);push(&mut bits,15,5);push(&mut bits,1,1);
        push(&mut bits,1,1);push(&mut bits,0,1);push(&mut bits,1,4);push(&mut bits,2,4);
        push(&mut bits,(body.len()/8-1) as u32,4);push(&mut bits,0,1);bits.extend(body);
        let mut bytes=vec![0;bits.len().div_ceil(8)];for(i,v)in bits.iter().enumerate(){if *v{bytes[i/8]|=0x80>>(i%8);}}bytes
    }
    #[test] fn abi_and_table_round_trip(){
        assert_eq!(std::mem::size_of::<TrimConfig>(),8);assert_eq!(std::mem::size_of::<TrimState>(),88);
        for field in 0..5 {for code in 0..if field<3{16}else{32}{
            let value=match field{0=>decode_trim_centre(code),1|2=>decode_trim_surround_or_height(code),_=>decode_y_balance(code>>4,code&15)};
            if let Ok(v)=value {assert_eq!(etsi_code(field,v).unwrap(),code);}
        }}
    }
    #[test] fn malformed_not_reinterpreted(){assert!(parse_proof(&[]).is_err());assert!(parse_proof(&[0;2]).is_err());}
    #[test] fn profile_selection_is_history_free_and_not_a_table_guess(){
        for warp in 0..4 {
            let raw=fixture(warp,6);let(p,profile)=parse_proof(&raw).unwrap();let t=update_trim(p.parsed(),TrimState::default()).unwrap();
            assert_eq!(t.warp,u32::from(warp));assert_eq!(t.configs[0].codes[0],6);assert_eq!(t.disabled_objects,0x4001);
            assert_eq!(profile,if warp<2{OamdParseProfile::EtsiStrict}else{OamdParseProfile::HomeCinemaTrim});
        }
        for _ in 0..2{
            assert!(parse_proof(&fixture(0,14)).unwrap_err().to_string().contains("ambiguous"));
            assert!(parse_proof(&fixture(1,14)).unwrap_err().to_string().contains("ambiguous"));
            assert!(parse_proof(&fixture(3,14)).is_ok());
        }
    }
    #[test] fn trim_state_retains_absence_and_rejects_duplicate_atomically(){
        let (proof,_)=parse_proof(&fixture(3,6)).unwrap();let mut payload=proof.parsed().clone();
        let state=update_trim(&payload,TrimState::default()).unwrap();
        payload.elements.clear();assert_eq!(update_trim(&payload,state).unwrap(),state);
        assert_eq!(update_trim(&payload,TrimState::default()).unwrap(),TrimState::default());
        payload.elements=vec![proof.parsed().elements[0].clone();2];assert!(update_trim(&payload,state).is_err());
    }
}
