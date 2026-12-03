//! Recovered Legacy HostConnect/Disconnect CSR flow, independent of Linux I/O.
//! Native 1024c380 / 1024c870 / 1022f550, re-analyzed 2026-11-17.
use anyhow::{ensure, Result};
use serde::Serialize;
use std::time::Duration;

pub trait RegisterIo {
    fn read_register(&mut self, descriptor: u32) -> Result<u32>;
    fn write_register(&mut self, descriptor: u32, value: u32) -> Result<()>;
    fn elapsed(&self) -> Duration;
    fn sleep(&mut self, duration: Duration);
}

pub fn storage_mode(io: &mut impl RegisterIo) -> Result<u32> {
    let value=io.read_register(0xf83a0080)?;
    ensure!([0,1,0x80,0x81].contains(&value), "invalid native storage mode {value:#x}");
    Ok(value)
}

fn wait_storage(io: &mut impl RegisterIo, connecting: bool) -> Result<()> {
    let start=io.elapsed();
    loop {
        let state=storage_mode(io)?;
        let complete=if connecting { matches!(state,0|0x80) } else { state!=0x80 };
        if complete { return Ok(()); }
        ensure!(io.elapsed().saturating_sub(start)<Duration::from_secs(5), "native storage transition timed out");
        io.sleep(Duration::from_millis(100));
    }
}

pub fn connect_prefix(io: &mut impl RegisterIo, secondary: u32) -> Result<()> {
    if secondary & (1<<2)!=0 {
        ensure!(storage_mode(io)?!=1, "camera configured for CompactFlash storage; refusing host acquisition");
    }
    if secondary & (1<<3)!=0 { io.write_register(0x38380024,1)?; }
    if secondary & (1<<2)!=0 { wait_storage(io,true)?; }
    Ok(())
}

/// Call only when HostPresent=1 was attempted by this connection.
pub fn disconnect_prefix(io: &mut impl RegisterIo, secondary: u32) -> Result<()> {
    if secondary & (1<<3)!=0 {
        io.write_register(0x38380024,0)?;
        io.sleep(Duration::from_millis(200));
        if secondary & (1<<2)!=0 { wait_storage(io,false)?; }
    }
    Ok(())
}

/// Original geometry/base/ISO getters select context 0 before each applicable
/// read. There is no established selector readback/restore; do not invent one.
pub fn sensor_read(io: &mut impl RegisterIo, secondary: u32, descriptor: u32) -> Result<u32> {
    if secondary & (1<<12)!=0 { io.write_register(0xf83902b4,0)?; }
    io.read_register(descriptor)
}

/// Legacy hardware WB is secondary CS48 bit4, never primary CS44 bit4.
/// Original 102311c0 writes float bits in argument order. NaN/nonpositive
/// channels mean unchanged; infinity is rejected before I/O as a local guard.
/// Enhanced bit8+bit5 belongs to group4 and must not use these registers.
pub fn write_legacy_white_balance(io:&mut impl RegisterIo, secondary:u32, values:[f32;3])->Result<()> {
    ensure!(secondary&(1<<8)==0,"Enhanced WB requires its own mode/CSR protocol");
    ensure!(secondary&(1<<4)!=0,"Legacy hardware WB is not advertised");
    ensure!(values.iter().all(|v|!v.is_infinite()),"infinite WB gain is rejected");
    for (descriptor,value) in [0xf8390298,0xf839029c,0xf83902a0].into_iter().zip(values) {
        if !value.is_nan() && value>f32::EPSILON {
            io.write_register(descriptor,value.to_bits())?;
        }
    }
    Ok(())
}

#[derive(Debug, Clone, Serialize, PartialEq)]
pub struct ExposureIso {
    pub base_iso: u32,
    pub selected_iso: u32,
    pub hardware_gain: u32,
    pub software_gain: u32,
}

/// Original 10251660 tags104/105/20b/20c, using actual camera gain and ISO.
pub fn read_direct_exposure(io: &mut impl RegisterIo, primary: u32, secondary: u32) -> Result<ExposureIso> {
    ensure!(primary&(1<<14)!=0, "direct ISO metadata requires CS44 bit14");
    let base=sensor_read(io,secondary,0x783a0030)?;
    let gain=if primary&(1<<17)!=0 { io.read_register(0x7839012c)? } else {0};
    ensure!(gain<=1, "invalid native hardware gain {gain}");
    let selected=io.read_register(0x7839014c)?;
    // Native clamps zero to one, and accepts base=0 as software factor 1.
    let software=if base==0 {1} else { ((selected/base)/if gain==1 {2} else {1}).max(1) };
    Ok(ExposureIso {base_iso:base,selected_iso:selected,hardware_gain:gain,software_gain:software})
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::VecDeque;
    #[derive(Debug,PartialEq)]
    enum Action {Read(u32),Write(u32,u32),Wait(u64)}
    struct Mock { answers:VecDeque<(u32,u32)>, actions:Vec<Action>, clock:Duration }
    impl Mock { fn new(answers:Vec<(u32,u32)>)->Self {Self{answers:answers.into(),actions:vec![],clock:Duration::ZERO}} }
    impl RegisterIo for Mock {
        fn read_register(&mut self,d:u32)->Result<u32>{self.actions.push(Action::Read(d));let (expected,v)=self.answers.pop_front().expect("unexpected read");assert_eq!(d,expected);Ok(v)}
        fn write_register(&mut self,d:u32,v:u32)->Result<()>{self.actions.push(Action::Write(d,v));Ok(())}
        fn elapsed(&self)->Duration{self.clock}
        fn sleep(&mut self,d:Duration){self.clock+=d;self.actions.push(Action::Wait(d.as_millis() as u64));}
    }
    #[test]
    fn native_storage_handshake_orders_host_present_and_polling() {
        let mut m=Mock::new(vec![(0xf83a0080,0x81),(0xf83a0080,0x81),(0xf83a0080,0x80)]);
        connect_prefix(&mut m,12).unwrap();
        assert_eq!(m.actions,vec![Action::Read(0xf83a0080),Action::Write(0x38380024,1),Action::Read(0xf83a0080),Action::Wait(100),Action::Read(0xf83a0080)]);
        let mut m=Mock::new(vec![(0xf83a0080,0x80),(0xf83a0080,1)]);
        disconnect_prefix(&mut m,12).unwrap();
        assert_eq!(m.actions,vec![Action::Write(0x38380024,0),Action::Wait(200),Action::Read(0xf83a0080),Action::Wait(100),Action::Read(0xf83a0080)]);
    }
    #[test]
    fn cf_and_invalid_modes_do_not_write_host_present() {
        for v in [1,2,0xffffffff] {
            let mut m=Mock::new(vec![(0xf83a0080,v)]);assert!(connect_prefix(&mut m,12).is_err());
            assert_eq!(m.actions,vec![Action::Read(0xf83a0080)]);
        }
    }
    #[test]
    fn storage_wait_is_bounded_and_legacy_backs_do_no_extra_io() {
        let mut m=Mock::new(vec![(0xf83a0080,0x81);52]);assert!(connect_prefix(&mut m,12).is_err());assert_eq!(m.clock,Duration::from_secs(5));
        let mut m=Mock::new(vec![]);connect_prefix(&mut m,1).unwrap();disconnect_prefix(&mut m,1).unwrap();assert!(m.actions.is_empty());
    }
    #[test]
    fn selector_is_per_read_and_direct_metadata_uses_actual_fields() {
        let mut m=Mock::new(vec![(0x783a0030,50),(0x7839012c,1),(0x7839014c,400)]);
        assert_eq!(read_direct_exposure(&mut m,(1<<14)|(1<<17),1<<12).unwrap(),ExposureIso{base_iso:50,selected_iso:400,hardware_gain:1,software_gain:4});
        assert_eq!(m.actions,vec![Action::Write(0xf83902b4,0),Action::Read(0x783a0030),Action::Read(0x7839012c),Action::Read(0x7839014c)]);
        let mut m=Mock::new(vec![(0x783a0030,50),(0x7839012c,3)]);
        assert!(read_direct_exposure(&mut m,(1<<14)|(1<<17),0).is_err());
    }
    #[test]
    fn hardware_wb_preserves_float_bits_and_original_channel_order() {
        let mut m=Mock::new(vec![]);
        write_legacy_white_balance(&mut m,1<<4,[1.97,1.,2.54]).unwrap();
        assert_eq!(m.actions,vec![Action::Write(0xf8390298,1.97f32.to_bits()),Action::Write(0xf839029c,1f32.to_bits()),Action::Write(0xf83902a0,2.54f32.to_bits())]);
        let mut m=Mock::new(vec![]);
        write_legacy_white_balance(&mut m,1<<4,[f32::NAN,0.,2.54]).unwrap();
        assert_eq!(m.actions,vec![Action::Write(0xf83902a0,2.54f32.to_bits())]);
    }
    #[test]
    fn hardware_wb_refuses_legacy_absent_or_enhanced_without_any_io() {
        for caps in [0,1,(1<<8)|(1<<5),(1<<8)|(1<<4)] {
            let mut m=Mock::new(vec![]);assert!(write_legacy_white_balance(&mut m,caps,[1.,1.,1.]).is_err());assert!(m.actions.is_empty());
        }
        let mut m=Mock::new(vec![]);assert!(write_legacy_white_balance(&mut m,1<<4,[1.,f32::INFINITY,1.]).is_err());assert!(m.actions.is_empty());
    }
}
