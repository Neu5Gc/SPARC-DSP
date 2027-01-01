//! SPARC extension: the home-cinema trim wire representation observed by
//! truehdd/oamd (97280c149b8be2ea94b40fdfad1931526e73236f, Apache-2.0).
//! This is deliberately separate from ETSI TS 103 420's normative tables.
//! Raw control codes are retained: in particular code 14 is -15 dB here,
//! whereas the ETSI table specifies -16 dB. No renderer policy is applied.

use crate::OamdError;
use openjoc_bitio::{BitRead, BitReader};
use serde::{Deserialize, Serialize};

#[derive(Clone, Copy, Debug, Eq, PartialEq, Deserialize, Serialize)]
#[repr(u8)]
pub enum HomeDownmix { Normal=0, RoomWarp=1, ProLogicIIx=2, LoRo=3 }

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq, Deserialize, Serialize)]
pub struct HomeTrimConfiguration {
    /// 0 default, 1 disabled, 2 custom. Absent controls remain absent, not zero.
    pub mode: u8,
    /// Centre, surround, height, top/bottom-Y, listener-Y in canonical order.
    pub codes: [Option<u8>; 5],
}

impl HomeTrimConfiguration {
    pub fn values(&self) -> [Option<f64>; 5] {
        std::array::from_fn(|i| self.codes[i].map(|code| {
            if i < 3 { home_trim_db(code).expect("checked four-bit code") }
            else { let sign=if code & 16 != 0 {1.0} else {-1.0};
                sign * f64::from((code & 15)+1)/16.0 }
        }))
    }
}

#[derive(Clone, Debug, PartialEq, Deserialize, Serialize)]
pub struct HomeTrimElement {
    pub downmix: HomeDownmix,
    pub global_mode: u8,
    pub configurations: [HomeTrimConfiguration; 9],
    pub disable_trim_per_object: Vec<bool>,
    pub consumed_bits: usize,
}

pub fn home_trim_db(code: u8) -> Result<f64,OamdError> {
    const DB: [f64;16]=[6.,3.,1.5,0.75,-0.75,-1.5,-3.,-4.5,-6.,-7.5,-9.,-10.5,-12.,-13.5,-15.,-36.];
    DB.get(usize::from(code)).copied().ok_or(OamdError::InvalidPropertyCode)
}

pub(crate) fn parse_home_trim_reader(reader: &mut BitReader<'_>, objects: u16)
    -> Result<HomeTrimElement,OamdError> {
    let start=reader.bits_remaining();
    let downmix=match reader.read_bits(2)? {
        0=>HomeDownmix::Normal,1=>HomeDownmix::RoomWarp,
        2=>HomeDownmix::ProLogicIIx,3=>HomeDownmix::LoRo,_=>unreachable!()
    };
    if reader.read_bits(2)?!=0 {return Err(OamdError::NonzeroReservedData);}
    let global_mode=reader.read_bits(2)? as u8;
    if global_mode==3 {return Err(OamdError::ReservedGlobalTrimMode);}
    let mut configurations=[HomeTrimConfiguration::default();9];
    if global_mode==2 {
        for config in &mut configurations {
            if reader.read_bit()? {continue;}
            if reader.read_bit()? {config.mode=1;continue;}
            config.mode=2;
            let presence=reader.read_bits(5)? as u8;
            for (i,code) in config.codes.iter_mut().enumerate() {
                if presence & (1<<i)!=0 {
                    let value=reader.read_bits(if i<3 {4} else {5})? as u8;
                    // The independent parser accepts these, but public tables
                    // still reserve positive surround/height values.
                    if (i==1 || i==2) && value<4 {return Err(OamdError::ReservedTrimCode{code:value});}
                    *code=Some(value);
                }
            }
        }
    }
    let mut disable_trim_per_object=vec![false;usize::from(objects)];
    if reader.read_bit()? {for disabled in &mut disable_trim_per_object { *disabled=reader.read_bit()?; }}
    Ok(HomeTrimElement{downmix,global_mode,configurations,disable_trim_per_object,
        consumed_bits:start-reader.bits_remaining()})
}
