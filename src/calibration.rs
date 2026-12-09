//! Phase One calibration identity/cache and the evidenced DLACSR download loop.
//!
//! Linux control encoding follows the original P1C1394 SYS destination header
//! and CaptureCore generic block fields. Static evidence is recorded under
//! evidence/c1-h25-native-20261104/address-encoding; online validation is pending.
use anyhow::{ensure, Context, Result};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::{fs, path::{Path, PathBuf}, time::{Duration, Instant}};
use crate::transport::{AsyncRegion, Transport};
use crate::device::Device;

pub const MAX_BLOCK: usize = 0xfc00;
pub const MAX_CALIBRATION: usize = 32 * 1024 * 1024;
pub const CALIBRATION_COMMAND: u16 = 0x2803;
pub const IMAGE_INFO_COMMAND: u16 = phaseone_raw_backend::enhanced::IMAGE_INFO_COMMAND;
const NATIVE_ASYNC_CAPACITY: u32 = 0xfffc;

/// Session-scoped binding. Prepared before image RX starts, then immutable for
/// every frame. A downloaded blob is not proof that all native correction
/// kernels have been reproduced, nor that the stored sensor samples are fixed.
#[derive(Debug, Clone, Serialize)]
pub struct CaptureCalibration {
    pub status: String,
    pub source: String,
    pub error: Option<String>,
    pub identity: Option<CalibrationIdentity>,
    pub profile: Option<PathBuf>,
    pub fullblob: Option<PathBuf>,
    pub sha256: Option<String>,
    pub raw_width: Option<u32>,
    pub raw_height: Option<u32>,
    pub cfa: Option<String>,
}
impl CaptureCalibration {
    pub fn not_requested() -> Self {
        Self {status:"not-requested".into(),source:"none".into(),error:None,identity:None,
            profile:None,fullblob:None,sha256:None,raw_width:None,raw_height:None,cfa:None}
    }
    /// Bind only after comparing against this frame's body, geometry and CFA.
    /// Missing/failed calibration must never borrow another serial's profile.
    pub fn bind_metadata(&self, device:&Device, meta:&mut serde_json::Value) {
        let verified=self.status=="available" && self.identity.as_ref().is_some_and(|id|
            device.serial.as_deref()==Some(id.serial.as_str()) && device.model_id==Some(id.model_id)
            && u64::from_str_radix(&device.guid,16).ok()==Some(id.guid))
            && meta["raw_width"].as_u64()==self.raw_width.map(u64::from)
            && meta["raw_height"].as_u64()==self.raw_height.map(u64::from)
            && meta["cfa"].as_str()==self.cfa.as_deref()
            && self.profile.is_some() && self.fullblob.is_some() && self.sha256.is_some();
        let mismatch=self.status=="available" && !verified;
        let status=if mismatch {"identity-geometry-mismatch"}else{&self.status};
        // sensor-u16le.bin is only unpacked/byte-swapped. Software gain, optical
        // black subtraction and defect repair belong to development, not here.
        meta["raw_black_domain"]=serde_json::json!("sensor-native-unsubtracted");
        meta["factory_static_corrected"]=serde_json::json!(false);
        meta["factory_defects_corrected"]=serde_json::json!(false);
        meta["factory_black_corrected"]=serde_json::json!(false);
        meta["factory_source_calibrated"]=serde_json::json!(false);
        if !meta["color_matrix"].is_null() && !meta["calibration_status"].is_null() {
            meta["color_matrix_reference_status"]=meta["calibration_status"].clone();
        }
        meta["calibration_status"]=serde_json::json!(status);
        meta["calibration_source"]=serde_json::json!(if verified {self.source.as_str()}else{"none"});
        meta["calibration_identity"]=serde_json::json!(self.identity);
        meta["calibration_error"]=serde_json::json!(if mismatch {Some("calibration does not match frame identity/geometry/CFA")}else{self.error.as_deref()});
        // Keep a historical reference-matrix fingerprint separate from the
        // current camera's calibration fingerprint.
        if !meta["calibration_sha256"].is_null() {
            meta["color_matrix_reference_calibration_sha256"]=meta["calibration_sha256"].clone();
        }
        meta["calibration_profile"]=if verified {serde_json::json!(self.profile)}else{serde_json::Value::Null};
        meta["calibration_fullblob"]=if verified {serde_json::json!(self.fullblob)}else{serde_json::Value::Null};
        meta["calibration_sha256"]=if verified {serde_json::json!(self.sha256)}else{serde_json::Value::Null};
        meta["calibration_available"]=serde_json::json!(verified);
        meta["calibration_corrections_applied_to_raw"]=serde_json::json!(false);
        meta["calibration_hardware_validation"]=serde_json::json!(if verified {"camera identity and full blob checked; per-model transport validation is recorded separately"}else{"current camera calibration unavailable"});
    }
}

/// Optional configuration: explicit CLI directory takes precedence over the
/// environment. No implicit shared working-directory cache is consulted here.
pub fn capture_calibration_directory(explicit:Option<&str>) -> Option<PathBuf> {
    explicit.filter(|v|!v.is_empty()).map(PathBuf::from)
        .or_else(||std::env::var_os("PHASEONE_CALIBRATION_DIR").filter(|v|!v.is_empty()).map(PathBuf::from))
}

/// Best-effort preparation before capture/listen. Errors retain the untouched
/// RAW path and are emitted/reported, never treated as successful calibration.
pub fn prepare_capture<T:Transport,F:FnMut(serde_json::Value)>(
    t:&mut T, device:&Device, directory:Option<&Path>, mut emit:F,
) -> CaptureCalibration {
    let Some(directory)=directory else {return CaptureCalibration::not_requested()};
    emit(serde_json::json!({"event":"calibration-preparing","serial":device.serial,"directory":directory,"image_receiver_started":false}));
    let result=(||->Result<CaptureCalibration>{
        ensure!(device.provider=="phase-one-csr" && device.recognized,"calibration download requires a recognized Phase One CSR provider");
        let caps=device.capabilities.as_ref().context("camera capabilities unavailable")?;
        ensure!(!caps.enhanced_mode,"Enhanced calibration download not yet verified");
        ensure!(t.checked_generation()?==device.generation,"bus reset before calibration preparation");
        ensure!(t.read(device.base("TSCSR")?+8)?==0,"image receiver is enabled; calibration preparation skipped");
        let serial=device.serial.as_deref().context("missing serial")?;
        ensure!(!serial.is_empty() && serial.bytes().all(|c|c.is_ascii_alphanumeric()||c==b'_'||c==b'-'),"unsafe calibration serial");
        let identity=CalibrationIdentity::read(t,device.base("CSCSR")?,u64::from_str_radix(&device.guid,16)?,serial,device.model_id.context("missing model ID")?)?;
        emit(serde_json::json!({"event":"calibration-identity","identity":identity,"read_only":true}));
        // Never infer Bayer order from resolution or from another model.
        let layout=device.model_id.and_then(crate::decode_profile::phase_one_profile)
            .and_then(|p|p.raw_layout.as_ref()).context("no evidenced RAW geometry/CFA for this model")?;
        ensure!(layout.width==caps.raw_width && layout.height==caps.raw_height
            && crate::decode_profile::sample_bytes_from_format(caps.pixel_format)==Some(layout.sample_bytes),"camera geometry/format differs from evidenced model layout");
        fs::create_dir_all(directory)?;
        let directory=fs::canonicalize(directory)?;
        let cache_path=directory.join(format!("{serial}.download-cache.json"));
        let cached=match CalibrationCache::load(&cache_path,&identity) {
            Ok(cache)=>cache,
            Err(error)=>{emit(serde_json::json!({"event":"calibration-cache-rejected","serial":serial,"error":format!("{error:#}"),"retry_download":true}));None}
        };
        let cache_hit=cached.is_some();
        let cache=if let Some(cache)=cached {cache}else{
            emit(serde_json::json!({"event":"calibration-download-started","identity":identity,"bytes":identity.length,"image_receiver_started":false}));
            let speed=((caps.transfer>>24).min(1)) as u8;
            let encoder=LinuxDownloadEncoder::new(speed,512)?;
            let cache=download_with_progress(t,identity,device.base("DLACSR")?,1u64<<32,Duration::from_secs(15),&encoder,
                |received,total,block,blocks|emit(serde_json::json!({"event":"calibration-download-progress","serial":serial,
                    "received_bytes":received,"total_bytes":total,"block":block,"blocks":blocks,"image_receiver_started":false})))?;
            cache.save(&cache_path)?;cache
        };
        ensure!(t.checked_generation()?==device.generation,"bus reset during calibration preparation");
        let profile=cache.export_renderer_profile(&directory,layout.width,layout.height,&layout.cfa)?;
        Ok(CaptureCalibration{status:"available".into(),source:if cache_hit {"camera-identity-matched-cache"}else{"camera-dlacsr-download"}.into(),error:None,
            identity:Some(cache.identity),fullblob:Some(profile.with_extension("bin")),profile:Some(profile),sha256:Some(cache.sha256),
            raw_width:Some(layout.width),raw_height:Some(layout.height),cfa:Some(layout.cfa.clone())})
    })();
    match result {
        Ok(binding)=>{emit(serde_json::json!({"event":"calibration-ready","calibration":binding,"raw_samples_corrected":false}));binding}
        Err(error)=>{let mut binding=CaptureCalibration::not_requested();binding.status="failed".into();binding.error=Some(format!("{error:#}"));
            emit(serde_json::json!({"event":"calibration-error","error":binding.error,"raw_capture_preserved":true,"image_receiver_started":false}));binding}
    }
}
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct CalibrationIdentity {
    pub guid: u64,
    pub serial: String,
    pub model_id: u32,
    pub length: u32,
    pub calibration_id: u16,
    pub extra_id: Option<u32>,
}
impl CalibrationIdentity {
    pub fn read<T: Transport>(t: &mut T, cs: u64, guid: u64, serial: &str, model_id: u32) -> Result<Self> {
        ensure!(!serial.is_empty() && serial.len() <= 64, "invalid calibration serial");
        let generation=t.checked_generation()?;
        let caps=t.read(cs.checked_add(0x44).context("CSR overflow")?)?;
        let length=t.read(cs.checked_add(0x64).context("CSR overflow")?)?;
        ensure!(length>0 && length as usize<=MAX_CALIBRATION,"invalid calibration length {length}");
        let calibration_id=t.read(cs.checked_add(0x68).context("CSR overflow")?)? as u16;
        let extra_id=if caps&2!=0 {Some(t.read(cs.checked_add(0x70).context("CSR overflow")?)?)}else{None};
        ensure!(generation==t.checked_generation()?,"bus reset while reading calibration identity");
        Ok(Self {guid,serial:serial.into(),model_id,length,calibration_id,extra_id})
    }
}
#[derive(Debug, Serialize, Deserialize)]
pub struct CalibrationCache {
    pub version: u32,
    pub identity: CalibrationIdentity,
    pub sha256: String,
    pub bytes: Vec<u8>,
}
impl CalibrationCache {
    pub fn new(identity: CalibrationIdentity, bytes: Vec<u8>) -> Result<Self> {
        validate_blob(&identity,&bytes)?;
        Ok(Self {version:1,sha256:format!("{:x}",Sha256::digest(&bytes)),identity,bytes})
    }
    /// Export only verified Bayer geometry. Retain the full blob for other
    /// calibration stages; the renderer currently applies its defect records.
    pub fn export_renderer_profile(&self, directory: &Path, width:u32, height:u32, cfa:&str) -> Result<std::path::PathBuf> {
        validate_blob(&self.identity,&self.bytes)?;
        ensure!(format!("{:x}",Sha256::digest(&self.bytes))==self.sha256,"calibration export checksum mismatch");
        ensure!(width>2&&height>2&&width<=32768&&height<=32768,"invalid renderer geometry");
        ensure!(["GBRG","RGGB","BGGR","GRBG"].contains(&cfa),"unverified Bayer layout");
        ensure!(self.identity.serial.bytes().all(|c|c.is_ascii_alphanumeric()||c==b'_'||c==b'-'),"unsafe cache serial");
        let u32at=|at:usize|u32::from_le_bytes(self.bytes[at..at+4].try_into().unwrap()) as usize;
        let directory_offset=u32at(8);let count=u32at(directory_offset);
        let mut records=Vec::<[u16;4]>::new();let mut unknown=std::collections::BTreeSet::new();
        for i in 0..count {let at=directory_offset+8+i*12;
            if u32at(at)!=0x400 {continue;}
            let size=u32at(at+4);let payload=u32at(at+8);ensure!(size%8==0,"invalid defect payload size");
            for p in (payload..payload+size).step_by(8) {
                let mut r=[0u16;4];for j in 0..4{r[j]=u16::from_le_bytes(self.bytes[p+j*2..p+j*2+2].try_into().unwrap());}
                ensure!((r[0] as u32)<width&&(r[1] as u32)<height,"defect outside verified geometry");
                if ![129,131,137].contains(&r[2]){unknown.insert(r[2]);}records.push(r);
            }
        }
        let profile=serde_json::json!({"serial":self.identity.serial,"model_id":self.identity.model_id,"raw_width":width,"raw_height":height,"cfa":cfa,"calibration_sha256":self.sha256,"calibration_identity":self.identity,"calibration_fullblob":format!("{}.bin",self.identity.serial),"source":"DLACSR camera calibration; factory coordinates with independent same-CFA repair","defects":records,"unhandled_defect_types":unknown,"raw_black_domain":"sensor-native-unsubtracted","all_native_corrections_implemented":false});
        fs::create_dir_all(directory)?;let path=directory.join(format!("{}.json",self.identity.serial));
        let blob=path.with_extension("bin");
        let blob_temporary=blob.with_extension(format!("bin.tmp-{}",std::process::id()));
        fs::write(&blob_temporary,&self.bytes)?;fs::rename(&blob_temporary,&blob)?;
        let temporary=path.with_extension(format!("json.tmp-{}",std::process::id()));
        fs::write(&temporary,serde_json::to_vec(&profile)?)?;fs::rename(&temporary,&path)?;
        Ok(path)
    }
    pub fn load(path: &Path, identity: &CalibrationIdentity) -> Result<Option<Self>> {
        if !path.exists(){return Ok(None)}
        // JSON u8 arrays are larger than the binary source. Bound before parse.
        ensure!(fs::metadata(path)?.len() <= (MAX_CALIBRATION as u64)*5,"oversized calibration cache");
        let c:Self=serde_json::from_slice(&fs::read(path)?)?;
        if c.version!=1 || c.identity!=*identity {return Ok(None)}
        validate_blob(identity,&c.bytes)?;
        ensure!(format!("{:x}",Sha256::digest(&c.bytes))==c.sha256,"calibration cache checksum mismatch");
        Ok(Some(c))
    }
    pub fn save(&self, path: &Path) -> Result<()> {
        validate_blob(&self.identity,&self.bytes)?;
        ensure!(format!("{:x}",Sha256::digest(&self.bytes))==self.sha256,"calibration cache checksum mismatch");
        let parent=path.parent().context("cache requires parent directory")?;
        fs::create_dir_all(parent)?;
        let tmp=path.with_extension(format!("tmp-{}",std::process::id()));
        use std::io::Write;
        let mut file=fs::OpenOptions::new().write(true).create_new(true).open(&tmp)?;
        let result=(||->Result<()> {file.write_all(&serde_json::to_vec(self)?)?;file.sync_all()?;fs::rename(&tmp,path)?;Ok(())})();
        if result.is_err(){let _=fs::remove_file(&tmp);} result
    }
}
/// Validate the known little-endian CAF directory and its per-unit serial tag.
/// Unknown endian/layouts are rejected rather than interpreted as H25.
pub fn validate_blob(identity: &CalibrationIdentity, bytes: &[u8]) -> Result<()> {
    ensure!(bytes.len()==identity.length as usize && bytes.len()>=12 && bytes.len()<=MAX_CALIBRATION,"calibration length mismatch");
    ensure!(&bytes[..4]==b"IIII","unsupported calibration byte order/layout");
    let u32at=|at:usize|->Result<u32>{Ok(u32::from_le_bytes(bytes.get(at..at+4).context("truncated calibration integer")?.try_into()?))};
    let directory=u32at(8)? as usize; let count=u32at(directory)? as usize;
    let end=directory.checked_add(8).and_then(|x|count.checked_mul(12).and_then(|n|x.checked_add(n))).context("calibration directory overflow")?;
    ensure!(end<=bytes.len(),"truncated calibration directory");
    let mut serial_found=false;
    for i in 0..count {
        let p=directory+8+i*12;let tag=u32at(p)?;let size=u32at(p+4)? as usize;let at=u32at(p+8)? as usize;
        if size==0 {continue}
        let payload=bytes.get(at..at.checked_add(size).context("calibration payload overflow")?).context("calibration payload out of bounds")?;
        if tag==0x407 {
            let serial=payload.split(|x|*x==0).next().unwrap_or_default();
            ensure!(serial==identity.serial.as_bytes(),"calibration blob serial differs from camera");serial_found=true;
        }
    }
    ensure!(serial_found,"calibration blob lacks verified serial tag 0x407"); Ok(())
}
#[derive(Debug, Clone, Copy)]
pub struct DownloadBlock { pub command:u16, pub sequence:u16, pub total:u16, pub actual:u16, pub aligned:u16 }
/// Platform-specific control encoding. The Linux implementation below uses
/// the cdev local node ID and allocated 48-bit address, not Windows placeholders.
pub trait DownloadControlEncoder {
    fn encode(&self, destination: AsyncRegion, block: DownloadBlock) -> Result<[u8;24]>;
}
/// Statically verified control header encoding. The caller supplies a speed
/// and max request size supported by both controller and camera. The original
/// Windows driver uses S200/512; do not infer controller capabilities from a
/// model name. This encoder does not itself send a command.
#[derive(Debug, Clone, Copy)]
pub struct LinuxDownloadEncoder { speed:u8, request_log2_minus_two:u8 }
impl LinuxDownloadEncoder {
    pub fn new(speed:u8, max_async_request:u32)->Result<Self> {
        ensure!(speed<=7,"invalid asynchronous speed code");
        ensure!(max_async_request>=4 && max_async_request<=4096 && max_async_request.is_power_of_two(),"async request must be a supported power of two from 4 to 4096");
        Ok(Self {speed,request_log2_minus_two:(max_async_request.trailing_zeros()-2) as u8})
    }
}
impl DownloadControlEncoder for LinuxDownloadEncoder {
    fn encode(&self, region:AsyncRegion, block:DownloadBlock)->Result<[u8;24]> {
        ensure!(region.local_node_id<=u16::MAX as u32 && region.local_node_id&0x3f!=0x3f,"invalid local 1394 node ID");
        ensure!(region.offset<(1u64<<48) && (block.aligned as u64)<=(1u64<<48)-region.offset && block.aligned as u32<=region.length,"invalid allocated destination range");
        // SYS 0x12eb4..12ed0: (localNode<<16)|AR_Off_High; AR_Off_Low;
        // each quadlet is then big-endian on the wire.
        let mut words=control_host_words([
            (region.local_node_id<<16)|((region.offset>>32)as u32),region.offset as u32],
            block,self.speed,self.request_log2_minus_two)?;
        if block.command == IMAGE_INFO_COMMAND {
            // P1C1394's command envelope advertises its full asynchronous
            // receive region while Q4 retains this block's logical length.
            ensure!(region.length >= NATIVE_ASYNC_CAPACITY
                && u64::from(NATIVE_ASYNC_CAPACITY) <= (1u64<<48)-region.offset,
                "ImageInfoBlock requires the native DLA receive capacity");
            words[2]=(words[2]&0xffff0000)|NATIVE_ASYNC_CAPACITY;
        }
        let mut output=[0;24];
        for (i,word) in words.iter().enumerate(){output[i*4..i*4+4].copy_from_slice(&word.to_be_bytes());}
        Ok(output)
    }
}
/// Records evidenced from FUN102237d0, before its platform/wire conversion.
/// `destination_words` are deliberately supplied by the verified backend.
pub fn control_host_words(destination_words:[u32;2], block:DownloadBlock, speed:u8, request_log2_minus_two:u8)->Result<[u32;6]> {
    ensure!(matches!(block.command, CALIBRATION_COMMAND | IMAGE_INFO_COMMAND),"unsupported DLA download command");
    ensure!(speed<=7 && request_log2_minus_two<=15,"download speed/request encoding overflow");
    ensure!(block.sequence>0 && block.sequence<=block.total && block.actual>0 && block.aligned>=block.actual && block.aligned as usize<=MAX_BLOCK && block.aligned%4==0,"invalid download block");
    Ok([destination_words[0],destination_words[1],block.aligned as u32 | (((speed as u32)<<8 | (request_log2_minus_two as u32)<<4)<<16),
        ((block.command as u32)<<16)|block.sequence as u32,((block.total as u32)<<16)|block.actual as u32,0])
}
pub fn download<T:Transport,E:DownloadControlEncoder>(t:&mut T, identity:CalibrationIdentity, dla:u64,
    local_address:u64, timeout:Duration, encoder:&E)->Result<CalibrationCache> {
    download_with_progress(t,identity,dla,local_address,timeout,encoder,|_,_,_,_|{})
}
pub fn download_with_progress<T:Transport,E:DownloadControlEncoder,F:FnMut(usize,usize,usize,usize)>(
    t:&mut T, identity:CalibrationIdentity, dla:u64, local_address:u64,
    timeout:Duration, encoder:&E, progress:F,
)->Result<CalibrationCache> {
    ensure!(identity.length>0 && identity.length as usize<=MAX_CALIBRATION,"invalid calibration length");
    let bytes=download_payload(t,dla,local_address,CALIBRATION_COMMAND,identity.length as usize,timeout,encoder,||false,progress)?;
    CalibrationCache::new(identity,bytes)
}

pub(crate) fn download_payload<T:Transport,E:DownloadControlEncoder>(
    t:&mut T, dla:u64, local_address:u64, command:u16, length:usize, timeout:Duration,
    encoder:&E, cancelled:impl Fn()->bool, mut progress:impl FnMut(usize,usize,usize,usize),
)->Result<Vec<u8>> {
    ensure!(length>0 && length<=MAX_CALIBRATION,"invalid DLA payload length");
    ensure!(matches!(command,CALIBRATION_COMMAND|IMAGE_INFO_COMMAND),"unsupported DLA download command");
    ensure!(command!=IMAGE_INFO_COMMAND || length % 4 == 0,"unaligned ImageInfoBlock length");
    ensure!(timeout>Duration::ZERO && timeout<=Duration::from_secs(60),"download timeout outside supported bounds");
    let blocks=length.div_ceil(MAX_BLOCK);
    ensure!(blocks<=u16::MAX as usize,"too many download blocks");
    ensure!(!cancelled(),"DLA download cancelled");
    let status_address=dla.checked_add(0x18).context("DLACSR overflow")?;
    let generation=t.checked_generation()?;
    let capacity=if command==IMAGE_INFO_COMMAND {NATIVE_ASYNC_CAPACITY}
        else {length.min(MAX_BLOCK).next_multiple_of(4) as u32};
    let region=t.async_start(local_address,capacity)?;
    let result=(||->Result<Vec<u8>>{
        ensure!(region.length >= capacity && region.offset < (1u64<<48),"invalid allocated async region");
        let mut bytes=Vec::with_capacity(length);
        for n in 0..blocks {
            ensure!(!cancelled(),"DLA download cancelled");
            ensure!(t.checked_generation()?==generation,"bus reset during DLA download");
            let actual=(length-bytes.len()).min(MAX_BLOCK);let aligned=actual.next_multiple_of(4);
            let b=DownloadBlock{command,sequence:(n+1)as u16,total:blocks as u16,actual:actual as u16,aligned:aligned as u16};
            let control=encoder.encode(region,b)?;
            t.write_block(dla,&control)?;
            let deadline=Instant::now()+timeout;let mut block=vec![0;aligned];let mut seen=vec![false;aligned];
            loop {
                ensure!(!cancelled(),"DLA download cancelled");
                ensure!(t.checked_generation()?==generation,"bus reset during DLA download");
                ensure!(Instant::now()<deadline,"DLA download block {} timed out",n+1);
                if let Some(p)=t.async_next(aligned,10)? {
                    ensure!(p.meta.generation==generation && p.meta.length as usize==p.payload.len(),"invalid async calibration metadata");
                    let at=usize::try_from(p.meta.offset.checked_sub(region.offset).context("async write before allocated region")?)?;
                    let end=at.checked_add(p.payload.len()).context("async write overflow")?;
                    ensure!(end<=aligned,"async calibration write outside current block");
                    for (i,value) in p.payload.into_iter().enumerate(){let k=at+i;if seen[k]{ensure!(block[k]==value,"conflicting duplicate calibration data");}else{seen[k]=true;}block[k]=value;}
                }
                // The camera may write just actual bytes; padding need not arrive.
                if seen[..actual].iter().all(|x|*x) {
                    let status=t.read(status_address)? & 0xffff;
                    ensure!(status<=1,"camera calibration download error status {status}");
                    if status==0 {break}
                }
            }
            bytes.extend_from_slice(&block[..actual]);
            progress(bytes.len(),length,n+1,blocks);
        }
        ensure!(t.checked_generation()?==generation,"bus reset after DLA download");
        Ok(bytes)
    })();
    match (result,t.async_stop()) {
        (Ok(bytes),Ok(()))=>Ok(bytes),
        (Err(error),Ok(()))=>Err(error),
        (Ok(_),Err(error))=>Err(error.context("release DLA receiver")),
        (Err(error),Err(cleanup))=>Err(error.context(format!("release DLA receiver also failed: {cleanup:#}"))),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use anyhow::bail;
    use crate::transport::{AsyncMeta,AsyncPacket,Packet};
    use std::collections::VecDeque;
    fn fixture() -> (CalibrationIdentity,Vec<u8>) {
        let mut b=vec![0;44];b[..4].copy_from_slice(b"IIII");b[4..8].copy_from_slice(&1u32.to_le_bytes());
        b[8..12].copy_from_slice(&24u32.to_le_bytes());b[12..21].copy_from_slice(b"CC001454\0");
        b[24..28].copy_from_slice(&1u32.to_le_bytes());b[32..36].copy_from_slice(&0x407u32.to_le_bytes());
        b[36..40].copy_from_slice(&9u32.to_le_bytes());b[40..44].copy_from_slice(&12u32.to_le_bytes());
        (CalibrationIdentity{guid:1,serial:"CC001454".into(),model_id:80,length:44,calibration_id:4,extra_id:None},b)
    }
    fn fixture_device() -> Device {
        let rom=crate::rom::Rom::from_wire(include!("../fixtures/h25-cc001193-rom.rs")).unwrap();
        let mut d=Device::identify("mock/h25",rom,7).unwrap();
        // A synthetic same-model body for testing the CC001454 blob fixture.
        d.serial=Some("CC001454".into());
        d.capabilities=Some(crate::device::Capabilities {cap44:0,cap48:0,transfer:0x02001000,
            raw_width:4134,raw_height:5488,pixel_format:0x4000,base_iso:50,gain_word:1000,
            enhanced_mode:false,emcsr_compatibility_mapping:false});d
    }
    struct PreparationMock {body:Vec<u8>,queue:VecDeque<AsyncPacket>,starts:usize,stops:usize,enabled:bool}
    impl Transport for PreparationMock {
        fn rom(&mut self)->Result<Vec<u32>>{bail!("not used during preparation")}
        fn generation(&self)->u32{7}
        fn read(&mut self,address:u64)->Result<u32>{
            let d=fixture_device();let cs=d.base("CSCSR")?;
            if address==d.base("TSCSR")?+8 {return Ok(self.enabled as u32)}
            Ok(if address==cs+0x64 {self.body.len() as u32}else if address==cs+0x68 {4}else{0})
        }
        fn write(&mut self,_:u64,_:u32)->Result<()>{bail!("preparation cannot configure capture")}
        fn rx_start(&mut self,_:u32,_:u32,_:u32)->Result<u32>{bail!("preparation cannot start image RX")}
        fn rx_next(&mut self,_:usize,_:u32)->Result<Option<Packet>>{bail!("image RX not allowed")}
        fn rx_stop(&mut self)->Result<()>{bail!("image RX not allowed")}
        fn async_start(&mut self,offset:u64,length:u32)->Result<AsyncRegion>{self.starts+=1;self.queue.push_back(packet(offset,self.body.clone()));Ok(AsyncRegion{offset,length,local_node_id:0xffc0})}
        fn write_block(&mut self,_:u64,bytes:&[u8])->Result<()>{ensure!(bytes.len()==24,"invalid control block");Ok(())}
        fn async_next(&mut self,_:usize,_:u32)->Result<Option<AsyncPacket>>{Ok(self.queue.pop_front())}
        fn async_stop(&mut self)->Result<()>{self.stops+=1;Ok(())}
    }
    #[test]
    fn capture_preparation_downloads_before_rx_then_reuses_identity_cache_and_binds() {
        let (_,body)=fixture();let d=fixture_device();
        let output=std::env::temp_dir().join(format!("phaseone-calibration-prepare-{}",std::process::id()));
        let _=fs::remove_dir_all(&output);
        let mut t=PreparationMock{body,queue:VecDeque::new(),starts:0,stops:0,enabled:false};
        let mut events=Vec::new();
        let prepared=prepare_capture(&mut t,&d,Some(&output),|e|events.push(e));
        assert_eq!(prepared.status,"available","{:?}",prepared.error);
        assert_eq!(prepared.source,"camera-dlacsr-download");assert_eq!(t.starts,1);assert_eq!(t.stops,1);
        assert!(events.iter().any(|e|e["event"]=="calibration-ready"));
        assert!(events.iter().any(|e|e["event"]=="calibration-download-progress" && e["received_bytes"]==44));
        assert_eq!(fs::read(prepared.fullblob.as_ref().unwrap()).unwrap(),t.body);
        assert!(prepared.profile.as_ref().unwrap().is_absolute());
        let cached=prepare_capture(&mut t,&d,Some(&output),|_|{});
        assert_eq!(cached.source,"camera-identity-matched-cache");assert_eq!(t.starts,1);
        let mut meta=serde_json::json!({"raw_width":4134,"raw_height":5488,"cfa":"GBRG"});
        prepared.bind_metadata(&d,&mut meta);
        assert_eq!(meta["calibration_available"],true);
        assert_eq!(meta["factory_static_corrected"],false);assert_eq!(meta["factory_black_corrected"],false);
        assert_eq!(meta["raw_black_domain"],"sensor-native-unsubtracted");
        for key in ["calibration_profile","calibration_fullblob","calibration_sha256"] {assert!(meta[key].is_string());}
        let mut other=fixture_device();other.serial=Some("CC001193".into());
        prepared.bind_metadata(&other,&mut meta);
        assert_eq!(meta["calibration_available"],false);assert!(meta["calibration_profile"].is_null());
        assert_eq!(meta["calibration_status"],"identity-geometry-mismatch");
        let _=fs::remove_dir_all(output);
    }
    #[test]
    fn preparation_failure_and_enabled_receiver_never_claim_calibration() {
        let (_,mut body)=fixture();body[12]=b'X';
        let d=fixture_device();let output=std::env::temp_dir().join(format!("phaseone-calibration-reject-{}",std::process::id()));
        let _=fs::remove_dir_all(&output);
        let mut t=PreparationMock{body,queue:VecDeque::new(),starts:0,stops:0,enabled:false};
        let failed=prepare_capture(&mut t,&d,Some(&output),|_|{});
        assert_eq!(failed.status,"failed");assert!(failed.profile.is_none());assert_eq!(t.stops,1);
        assert!(!output.join("CC001454.json").exists());
        t.enabled=true;let before=t.starts;
        let busy=prepare_capture(&mut t,&d,Some(&output),|_|{});
        assert_eq!(busy.status,"failed");assert_eq!(t.starts,before);
        let missing=prepare_capture(&mut t,&d,None,|_|panic!("unrequested preparation must perform no I/O"));
        assert_eq!(missing.status,"not-requested");assert_eq!(t.starts,before);
        let _=fs::remove_dir_all(output);
    }
    #[test]
    fn preparation_geometry_and_metadata_cfa_are_independently_checked() {
        let (_,body)=fixture();let mut d=fixture_device();d.capabilities.as_mut().unwrap().raw_width=3120;
        let output=std::env::temp_dir().join(format!("phaseone-calibration-geometry-{}",std::process::id()));
        let mut t=PreparationMock{body,queue:VecDeque::new(),starts:0,stops:0,enabled:false};
        let rejected=prepare_capture(&mut t,&d,Some(&output),|_|{});
        assert_eq!(rejected.status,"failed");assert_eq!(t.starts,0);
        let d=fixture_device();
        let binding=CaptureCalibration{status:"available".into(),source:"test".into(),error:None,
            identity:Some(CalibrationIdentity{guid:u64::from_str_radix(&d.guid,16).unwrap(),..fixture().0}),
            profile:Some(PathBuf::from("/mock/CC001454.json")),fullblob:Some(PathBuf::from("/mock/CC001454.bin")),sha256:Some("test".into()),
            raw_width:Some(4134),raw_height:Some(5488),cfa:Some("GBRG".into())};
        let mut wrong_cfa=serde_json::json!({"raw_width":4134,"raw_height":5488,"cfa":"RGGB"});
        binding.bind_metadata(&d,&mut wrong_cfa);assert_eq!(wrong_cfa["calibration_available"],false);
    }
    struct Mock {queue:VecDeque<AsyncPacket>,writes:usize,stops:usize}
    impl Transport for Mock {
        fn rom(&mut self)->Result<Vec<u32>>{bail!("unused")}
        fn read(&mut self,_:u64)->Result<u32>{Ok(0)}
        fn write(&mut self,_:u64,_:u32)->Result<()>{bail!("unexpected quadlet device write")}
        fn generation(&self)->u32{7}
        fn rx_start(&mut self,_:u32,_:u32,_:u32)->Result<u32>{bail!("unused")}
        fn rx_next(&mut self,_:usize,_:u32)->Result<Option<Packet>>{bail!("unused")}
        fn rx_stop(&mut self)->Result<()>{Ok(())}
        fn write_block(&mut self,_:u64,b:&[u8])->Result<()>{ensure!(b.len()==24,"bad control size");self.writes+=1;Ok(())}
        fn async_start(&mut self,offset:u64,length:u32)->Result<AsyncRegion>{Ok(AsyncRegion{offset,length,local_node_id:0xffc0})}
        fn async_next(&mut self,_:usize,_:u32)->Result<Option<AsyncPacket>>{Ok(self.queue.pop_front())}
        fn async_stop(&mut self)->Result<()>{self.stops+=1;Ok(())}
    }
    struct MockEncoder {reject:bool}
    impl DownloadControlEncoder for MockEncoder {
        fn encode(&self,_:AsyncRegion,b:DownloadBlock)->Result<[u8;24]>{
            ensure!(!self.reject,"destination encoding is unverified");
            ensure!(b.command==0x2803&&b.sequence==1&&b.total==1,"bad command/sequence");Ok([0;24])
        }
    }
    fn packet(offset:u64,payload:Vec<u8>)->AsyncPacket {
        AsyncPacket{meta:AsyncMeta{offset,length:payload.len()as u32,generation:7,..Default::default()},payload}
    }
    #[test]
    #[cfg(phaseone_local_h25_fixture)]
    fn native_h25_blob_exports_serial_bound_renderer_profile() {
        let bytes=include_bytes!("../profiles/calibration/CC001454.bin").to_vec();
        let identity=CalibrationIdentity{guid:1,serial:"CC001454".into(),model_id:80,length:bytes.len() as u32,calibration_id:0,extra_id:None};
        let cache=CalibrationCache::new(identity,bytes).unwrap();
        let output=std::env::temp_dir().join(format!("phaseone-calibration-native-{}",std::process::id()));
        let profile=cache.export_renderer_profile(&output,4134,5488,"GBRG").unwrap();
        let json:serde_json::Value=serde_json::from_slice(&fs::read(profile).unwrap()).unwrap();
        assert_eq!(json["serial"],"CC001454");assert_eq!(json["defects"].as_array().unwrap().len(),4916);
        assert!(json["defects"].as_array().unwrap().iter().any(|r|r==&serde_json::json!([1755,0,137,0])));
        assert!(cache.export_renderer_profile(&output,10,10,"GBRG").is_err());
        assert!(cache.export_renderer_profile(&output,4134,5488,"MONO").is_err());
        let _=fs::remove_dir_all(output);
    }
    #[test]
    fn unit_serial_and_directory_bounds_are_required() {
        let (mut id,mut b)=fixture();assert!(validate_blob(&id,&b).is_ok());
        id.serial="CC001193".into();assert!(validate_blob(&id,&b).is_err());
        id.serial="CC001454".into();b[8..12].copy_from_slice(&u32::MAX.to_le_bytes());assert!(validate_blob(&id,&b).is_err());
    }
    #[test]
    fn cache_requires_the_complete_live_identity_and_valid_checksum() {
        let (id,body)=fixture();let cache=CalibrationCache::new(id.clone(),body).unwrap();
        let directory=std::env::temp_dir().join(format!("phaseone-calibration-cache-id-{}",std::process::id()));
        let path=directory.join("CC001454.download-cache.json");cache.save(&path).unwrap();
        assert!(CalibrationCache::load(&path,&id).unwrap().is_some());
        let mut identities=Vec::new();
        let mut other=id.clone();other.serial="CC001193".into();identities.push(other);
        let mut other=id.clone();other.model_id=0x42;identities.push(other);
        let mut other=id.clone();other.guid+=1;identities.push(other);
        let mut other=id.clone();other.calibration_id+=1;identities.push(other);
        let mut other=id.clone();other.extra_id=Some(123);identities.push(other);
        let mut other=id.clone();other.length+=4;identities.push(other);
        for identity in identities {assert!(CalibrationCache::load(&path,&identity).unwrap().is_none());}
        let mut corrupt:serde_json::Value=serde_json::from_slice(&fs::read(&path).unwrap()).unwrap();
        corrupt["sha256"]=serde_json::json!("incorrect");fs::write(&path,serde_json::to_vec(&corrupt).unwrap()).unwrap();
        assert!(CalibrationCache::load(&path,&id).is_err());
        let _=fs::remove_dir_all(directory);
    }
    #[test]
    fn fragmented_out_of_order_download_requires_complete_bytes_and_releases_region() {
        let (id,b)=fixture();let mut t=Mock{queue:VecDeque::from([packet(0x1014,b[20..].to_vec()),packet(0x1000,b[..20].to_vec())]),writes:0,stops:0};
        let c=download(&mut t,id,0x2000,0x1000,Duration::from_millis(100),&MockEncoder{reject:false}).unwrap();
        assert_eq!(c.bytes,b);assert_eq!(t.writes,1);assert_eq!(t.stops,1);
    }
    #[test]
    fn conflicting_repeated_range_fails_and_cleans_up() {
        let (id,b)=fixture();let mut wrong=b[..20].to_vec();wrong[0]^=1;
        let mut t=Mock{queue:VecDeque::from([packet(0x1000,b[..20].to_vec()),packet(0x1000,wrong)]),writes:0,stops:0};
        assert!(download(&mut t,id,0x2000,0x1000,Duration::from_millis(100),&MockEncoder{reject:false}).is_err());assert_eq!(t.stops,1);
    }
    #[test]
    fn unverified_address_encoder_cannot_send_camera_command() {
        let(id,_)=fixture();let mut t=Mock{queue:VecDeque::new(),writes:0,stops:0};
        assert!(download(&mut t,id,0x2000,0x1000,Duration::from_millis(100),&MockEncoder{reject:true}).is_err());assert_eq!(t.writes,0);assert_eq!(t.stops,1);
    }
    #[test]
    fn linux_encoder_packs_verified_node_address_and_block_fields_big_endian() {
        let encoder=LinuxDownloadEncoder::new(1,512).unwrap();
        let region=AsyncRegion{offset:0x123456789abc,length:44,local_node_id:0xffc2};
        let block=DownloadBlock{command:0x2803,sequence:1,total:1,actual:44,aligned:44};
        let encoded=encoder.encode(region,block).unwrap();
        assert_eq!(encoded,[0xff,0xc2,0x12,0x34,0x56,0x78,0x9a,0xbc,
            0x01,0x70,0x00,0x2c,0x28,0x03,0x00,0x01,0x00,0x01,0x00,0x2c,0,0,0,0]);
        let invalid=AsyncRegion{offset:1u64<<48,..region};assert!(encoder.encode(invalid,block).is_err());
        let broadcast=AsyncRegion{local_node_id:0xffff,..region};assert!(encoder.encode(broadcast,block).is_err());
        assert!(LinuxDownloadEncoder::new(1,513).is_err());
    }
    #[test]
    fn final_fragment_keeps_one_based_sequence_total_and_actual_length() {
        let encoder=LinuxDownloadEncoder::new(1,512).unwrap();
        let b=DownloadBlock{command:0x2803,sequence:16,total:16,actual:4472,aligned:4472};
        let wire=encoder.encode(AsyncRegion{offset:0xfffff0df0000,length:MAX_BLOCK as u32,local_node_id:0xffc0},b).unwrap();
        assert_eq!(&wire[..8],&[0xff,0xc0,0xff,0xff,0xf0,0xdf,0,0]);
        assert_eq!(&wire[12..20],&[0x28,0x03,0,16,0,16,0x11,0x78]);
    }

}
