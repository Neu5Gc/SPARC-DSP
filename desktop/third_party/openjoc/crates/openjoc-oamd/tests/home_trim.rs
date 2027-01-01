use openjoc_oamd::*;

// Public parser test data, Apache-2.0, truehdd/oamd@97280c149b8be2ea94b40fdfad1931526e73236f
// src/payload.rs TEST_DATA_TRIM. Expected controls independently asserted in
// truehdd/truehdd@02d29cd0f8f9163d8951a4a33e55328a2261bf8a src/damf.rs.
const CONTROL: &[u8]=&[
    0x1F,0x88,0x4B,0x80,0x00,0xA2,0x70,0x00,0x80,0x40,0xE4,0x0B,0x40,0x81,0xDF,0x02,
    0x01,0x03,0x80,0xFC,0x02,0x07,0xD4,0x5A,0x04,0x0F,0xF0,0x10,0x08,0x1C,0x0F,0xA0,
    0x10,0x38,0x00,0x7C,0x20,0x7F,0x9F,0x80,0x40,0xFF,0x7D,0x00,0x81,0xFE,0x03,0xE1,
    0x03,0x81,0xF7,0xC2,0x07,0xFB,0xEF,0x84,0x0E,0x00,0x10,0x08,0x1C,0x00,0x20,0x10,
    0x02,0xB2,0x20,0xCC,0xE6,0xAB,0xEF,0x0C,0xED,0x0D,0x29,0x86,0x85,0x80];
fn parse(raw:&[u8])->Result<OamdPayload,OamdError>{
    parse_oamd_payload_with_profile(raw,OamdDecoderConfig::default(),OamdParseProfile::HomeCinemaTrim,11)
}
fn trim(p:&OamdPayload)->&HomeTrimElement {
    p.elements.iter().find_map(|e|if let OamdElement::HomeTrim(t)=&e.element{Some(t)}else{None}).unwrap()
}
#[test] fn independent_public_control(){
    let p=parse(CONTROL).unwrap();let t=trim(&p);
    assert_eq!(t.downmix,HomeDownmix::ProLogicIIx);assert_eq!(t.global_mode,2);
    let expected=[(-3.,-4.5),(-9.,0.),(-4.5,-3.),(0.,0.),(-7.5,-0.75),(0.,0.),(0.,0.),(-6.,-1.5),(0.,0.)];
    for (i,(surround,height)) in expected.iter().enumerate(){let v=t.configurations[i].values();
        assert_eq!(v[1].unwrap_or(0.),*surround);assert_eq!(v[2].unwrap_or(0.),*height);}
    assert_eq!(t.configurations[1].values()[3],Some(1.));
    assert_eq!(t.configurations[1].values()[4],Some(-1.));
    assert_eq!(parse_oamd_payload(CONTROL).unwrap_err(),OamdError::ReservedWarpMode{code:2});
}
#[test] fn bounded_truncation_and_provenance(){
    for n in 0..CONTROL.len(){assert!(parse(&CONTROL[..n]).is_err(),"truncated length {n}");}
    assert!(parse_oamd_payload_with_profile(CONTROL,OamdDecoderConfig::default(),OamdParseProfile::HomeCinemaTrim,14).is_err());
    let proof=ParsedOamdProof::parse_with_profile(CONTROL,OamdDecoderConfig::default(),OamdParseProfile::HomeCinemaTrim,11).unwrap();
    assert!(proof.into_matching_payload(CONTROL,OamdDecoderConfig::default(),OamdParseProfile::EtsiStrict,None).is_none());
}
fn set(raw:&mut[u8],start:usize,width:usize,value:u64){for i in 0..width{
    let bit=0x80>>(start+i)%8;let b=&mut raw[(start+i)/8];*b=(*b & !bit)|if value&(1<<(width-1-i))!=0{bit}else{0};
}}
#[test] fn reserved_header_padding_not_repaired(){
    let trace=trace_oamd_payload(CONTROL).unwrap();let element=trace.elements.iter().find(|e|e.id==2).unwrap();
    let warp=element.warp_mode_start_bit.unwrap();
    for (start,width,value) in [(warp+2,2,1),(warp+4,2,3)]{
        let mut raw=CONTROL.to_vec();set(&mut raw,start,width,value);assert!(parse(&raw).is_err());}
    let mut raw=CONTROL.to_vec();let last=raw.len()*8-1;set(&mut raw,last,1,1);assert!(parse(&raw).is_err());
    for code in 0..4{let mut raw=CONTROL.to_vec();set(&mut raw,warp,2,code);
        assert_eq!(trim(&parse(&raw).unwrap()).downmix as u8,code as u8);}
}
#[test] fn profile_tables_remain_distinct(){
    assert_eq!(home_trim_db(14),Ok(-15.));assert_eq!(decode_trim_centre(14),Ok(-16.));
    assert!(home_trim_db(16).is_err());
}
