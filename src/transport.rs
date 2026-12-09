use anyhow::{bail, Result};
use serde::Serialize;

#[repr(C)]
#[derive(Debug, Default, Clone, Copy, Serialize)]
pub struct PacketMeta {
    pub length: u32,
    pub header: u32,
    pub timestamp: u32,
    pub generation: u32,
    pub slot: u32,
}
#[derive(Debug, Clone)]
pub struct Packet {
    pub meta: PacketMeta,
    pub payload: Vec<u8>,
}

#[repr(C)]
#[derive(Debug, Default, Clone, Copy)]
pub struct AsyncMeta {
    pub offset: u64,
    pub length: u32,
    pub generation: u32,
    pub source_node_id: u32,
    pub destination_node_id: u32,
    pub card: u32,
}
#[derive(Debug, Clone, Copy)]
pub struct AsyncRegion { pub offset: u64, pub length: u32, pub local_node_id: u32 }
#[derive(Debug)]
pub struct AsyncPacket { pub meta: AsyncMeta, pub payload: Vec<u8> }

pub trait Transport {
    /// Raw block bytes are already in wire order; no implicit quadlet swapping.
    fn write_block(&mut self, _address: u64, _bytes: &[u8]) -> Result<()> { bail!("Block writes unsupported by transport") }
    fn async_start(&mut self, _address: u64, _length: u32) -> Result<AsyncRegion> { bail!("Async download receiver unsupported by transport") }
    fn async_next(&mut self, _capacity: usize, _timeout_ms: u32) -> Result<Option<AsyncPacket>> { bail!("Async download receiver unsupported by transport") }
    fn async_stop(&mut self) -> Result<()> { Ok(()) }
    fn rom(&mut self) -> Result<Vec<u32>>;
    fn read(&mut self, address: u64) -> Result<u32>;
    fn write(&mut self, address: u64, value: u32) -> Result<()>;
    fn generation(&self) -> u32;
    fn checked_generation(&self) -> Result<u32> { Ok(self.generation()) }
    fn path_speed(&mut self) -> Result<u32> { Ok(2) }
    fn rx_start(&mut self, packet_bytes: u32, packets: u32, speed: u32) -> Result<u32>;
    fn rx_next(&mut self, capacity: usize, timeout_ms: u32) -> Result<Option<Packet>>;
    fn rx_flush(&mut self) -> Result<()> { Ok(()) }
    fn rx_quiesce(&mut self) -> Result<()> { Ok(()) }
    fn rx_stop(&mut self) -> Result<()>;
}

#[cfg(target_os = "linux")]
mod platform {
    use super::*;
    use anyhow::{ensure, Context};
    use std::ffi::{CStr, CString};
    use std::os::raw::{c_char, c_int};
    use std::ptr::NonNull;
    #[repr(C)]
    struct P1Fw {
        _private: [u8; 0],
    }
    extern "C" {
        fn p1_fw_open(path: *const c_char, error: *mut c_char, cap: usize) -> *mut P1Fw;
        fn p1_fw_close(fw: *mut P1Fw);
        fn p1_fw_rom(fw: *mut P1Fw, words: *mut u32, capacity: usize, actual: *mut usize) -> c_int;
        fn p1_fw_read(fw: *mut P1Fw, address: u64, value: *mut u32) -> c_int;
        fn p1_fw_write(fw: *mut P1Fw, address: u64, value: u32) -> c_int;
        fn p1_fw_write_block(fw: *mut P1Fw, address: u64, data: *const u8, length: u32) -> c_int;
        fn p1_fw_async_start(fw: *mut P1Fw, address: u64, length: u32, allocated: *mut u64, local_node_id: *mut u32) -> c_int;
        fn p1_fw_async_next(fw: *mut P1Fw, data: *mut u8, capacity: usize, meta: *mut AsyncMeta, timeout_ms: u32) -> c_int;
        fn p1_fw_async_stop(fw: *mut P1Fw) -> c_int;
        fn p1_fw_generation(fw: *mut P1Fw) -> u32;
        fn p1_fw_get_generation(fw: *mut P1Fw, generation: *mut u32) -> c_int;
        fn p1_fw_path_speed(fw: *mut P1Fw) -> c_int;
        fn p1_fw_rx_start(
            fw: *mut P1Fw,
            packet_bytes: u32,
            packets: u32,
            speed: u32,
            channel: *mut u32,
        ) -> c_int;
        fn p1_fw_rx_next(
            fw: *mut P1Fw,
            data: *mut u8,
            capacity: usize,
            meta: *mut PacketMeta,
            timeout_ms: u32,
        ) -> c_int;
        fn p1_fw_rx_stop(fw: *mut P1Fw) -> c_int;
        fn p1_fw_rx_flush(fw: *mut P1Fw) -> c_int;
        fn p1_fw_rx_quiesce(fw: *mut P1Fw) -> c_int;
        fn p1_fw_error(fw: *mut P1Fw) -> *const c_char;
    }
    pub struct Native {
        ptr: NonNull<P1Fw>,
    }
    impl Native {
        pub fn open(path: &str) -> Result<Self> {
            let path = CString::new(path)?;
            let mut error = [0 as c_char; 1024];
            let ptr = unsafe { p1_fw_open(path.as_ptr(), error.as_mut_ptr(), error.len()) };
            let ptr = NonNull::new(ptr).with_context(|| {
                unsafe { CStr::from_ptr(error.as_ptr()) }
                    .to_string_lossy()
                    .into_owned()
            })?;
            Ok(Self { ptr })
        }
        fn checked(&self, rc: c_int) -> Result<()> {
            if rc < 0 {
                bail!(
                    "{}",
                    unsafe { CStr::from_ptr(p1_fw_error(self.ptr.as_ptr())) }.to_string_lossy()
                );
            }
            Ok(())
        }
    }
    impl Drop for Native {
        fn drop(&mut self) {
            unsafe { p1_fw_close(self.ptr.as_ptr()) }
        }
    }
    impl Transport for Native {
        fn write_block(&mut self, address: u64, data: &[u8]) -> Result<()> {
            let length = u32::try_from(data.len()).context("block write length overflow")?;
            self.checked(unsafe { p1_fw_write_block(self.ptr.as_ptr(),address,data.as_ptr(),length) })
        }
        fn async_start(&mut self, address: u64, length: u32) -> Result<AsyncRegion> {
            let mut offset=0; let mut local_node_id=0;
            self.checked(unsafe { p1_fw_async_start(self.ptr.as_ptr(),address,length,&mut offset,&mut local_node_id) })?;
            Ok(AsyncRegion {offset,length,local_node_id})
        }
        fn async_next(&mut self, capacity: usize, timeout_ms: u32) -> Result<Option<AsyncPacket>> {
            let mut payload=vec![0;capacity]; let mut meta=AsyncMeta::default();
            let rc=unsafe {p1_fw_async_next(self.ptr.as_ptr(),payload.as_mut_ptr(),capacity,&mut meta,timeout_ms)};
            self.checked(rc)?; if rc==0 {return Ok(None)}
            ensure!(meta.length as usize <= capacity,"async payload overflow");
            payload.truncate(meta.length as usize); Ok(Some(AsyncPacket {meta,payload}))
        }
        fn async_stop(&mut self) -> Result<()> {self.checked(unsafe {p1_fw_async_stop(self.ptr.as_ptr())})}
        fn rom(&mut self) -> Result<Vec<u32>> {
            let mut words = vec![0u32; 65536];
            let mut actual = 0usize;
            self.checked(unsafe {
                p1_fw_rom(
                    self.ptr.as_ptr(),
                    words.as_mut_ptr(),
                    words.len(),
                    &mut actual,
                )
            })?;
            ensure!(actual <= words.len(), "native ROM length overflow");
            words.truncate(actual);
            Ok(words)
        }
        fn read(&mut self, address: u64) -> Result<u32> {
            let mut value = 0;
            self.checked(unsafe { p1_fw_read(self.ptr.as_ptr(), address, &mut value) })?;
            Ok(value)
        }
        fn write(&mut self, address: u64, value: u32) -> Result<()> {
            self.checked(unsafe { p1_fw_write(self.ptr.as_ptr(), address, value) })
        }
        fn generation(&self) -> u32 {
            unsafe { p1_fw_generation(self.ptr.as_ptr()) }
        }
        fn checked_generation(&self) -> Result<u32> {
            let mut generation = 0;
            self.checked(unsafe { p1_fw_get_generation(self.ptr.as_ptr(), &mut generation) })?;
            Ok(generation)
        }
        fn path_speed(&mut self) -> Result<u32> {
            let speed = unsafe { p1_fw_path_speed(self.ptr.as_ptr()) };
            self.checked(speed)?;
            Ok(speed as u32)
        }
        fn rx_start(&mut self, packet_bytes: u32, packets: u32, speed: u32) -> Result<u32> {
            let mut channel = 0;
            self.checked(unsafe {
                p1_fw_rx_start(
                    self.ptr.as_ptr(),
                    packet_bytes,
                    packets,
                    speed,
                    &mut channel,
                )
            })?;
            Ok(channel)
        }
        fn rx_next(&mut self, capacity: usize, timeout_ms: u32) -> Result<Option<Packet>> {
            let mut data = vec![0u8; capacity];
            let mut meta = PacketMeta::default();
            let rc = unsafe {
                p1_fw_rx_next(
                    self.ptr.as_ptr(),
                    data.as_mut_ptr(),
                    capacity,
                    &mut meta,
                    timeout_ms,
                )
            };
            self.checked(rc)?;
            if rc == 0 {
                return Ok(None);
            }
            ensure!(
                meta.length as usize <= capacity,
                "native packet length overflow"
            );
            data.truncate(meta.length as usize);
            Ok(Some(Packet {
                meta,
                payload: data,
            }))
        }
        fn rx_stop(&mut self) -> Result<()> {
            self.checked(unsafe { p1_fw_rx_stop(self.ptr.as_ptr()) })
        }
        fn rx_flush(&mut self) -> Result<()> {
            self.checked(unsafe { p1_fw_rx_flush(self.ptr.as_ptr()) })
        }
        fn rx_quiesce(&mut self) -> Result<()> {
            self.checked(unsafe { p1_fw_rx_quiesce(self.ptr.as_ptr()) })
        }
    }
}
#[cfg(not(target_os = "linux"))]
mod platform {
    use super::*;
    pub struct Native;
    impl Native {
        pub fn open(_: &str) -> Result<Self> {
            bail!("FireWire capture requires Linux firewire-cdev; inspect-rom is available on this host")
        }
    }
    impl Transport for Native {
        fn rom(&mut self) -> Result<Vec<u32>> {
            bail!("Linux required")
        }
        fn read(&mut self, _: u64) -> Result<u32> {
            bail!("Linux required")
        }
        fn write(&mut self, _: u64, _: u32) -> Result<()> {
            bail!("Linux required")
        }
        fn generation(&self) -> u32 {
            0
        }
        fn rx_start(&mut self, _: u32, _: u32, _: u32) -> Result<u32> {
            bail!("Linux required")
        }
        fn rx_next(&mut self, _: usize, _: u32) -> Result<Option<Packet>> {
            bail!("Linux required")
        }
        fn rx_stop(&mut self) -> Result<()> {
            Ok(())
        }
    }
}
pub use platform::Native;
