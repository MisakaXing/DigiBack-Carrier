//! Offline H25 matched-dark mathematics recovered from CaptureCore x86.
//!
//! Evidence: evidence/h25-dark-source-20261104/README.md. This module does not
//! acquire a dark frame, select a compatible cache entry, or send commands.
//! Call only on uncorrected sensor data, before static spatial calibration.
use anyhow::{ensure, Context, Result};
use serde::{Serialize, Deserialize};
use serde_json::{Value, json};

/// One explicitly selected image, never an automatically reusable dark cache.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct H25DarkRequest {
    pub serial:String, pub guid:String, pub iso:u32, pub exposure_microseconds:u32,
    pub reference_sensor_sha256:String,
}
impl H25DarkRequest {
    pub fn from_metadata(meta:&Value)->Result<Self> {
        ensure!(meta["model_id"]==0x50 && meta["raw_width"]==4134 && meta["raw_height"]==5488
            && meta["cfa"]=="GBRG","dark acquisition currently supports evidenced H25 geometry only");
        ensure!(meta["factory_black_corrected"]==false,"reference must be explicitly uncorrected RAW");
        ensure!(meta["factory_static_corrected"]!=true && meta["factory_source_calibrated"]!=true
            && meta["factory_defects_corrected"]!=true,"matched-dark must precede static/source/defect calibration");
        let serial=meta["serial"].as_str().filter(|s|!s.is_empty()).context("reference serial missing")?.to_string();
        let guid=meta["guid"].as_str().context("reference GUID missing")?.to_string();
        let iso=u32::try_from(meta["iso"].as_u64().context("reference ISO missing")?)?;
        let us=u32::try_from(meta["camera_status"]["exposure_microseconds"].as_u64().context("reference exposure missing")?)?;
        ensure!(us>0 && us%1000==0,"native dark setup needs an integral tag101 millisecond exposure");
        let hash=meta["sensor_sha256"].as_str().context("reference sensor SHA missing")?;
        ensure!(hash.len()==64 && hash.bytes().all(|c|c.is_ascii_hexdigit()),"invalid reference sensor SHA");
        Ok(Self{serial,guid,iso,exposure_microseconds:us,reference_sensor_sha256:hash.to_lowercase()})
    }
    /// Original FUN10230f70: ceil(max(request, step)/step), capped at 65535.
    pub fn integration_ticks(&self,step:u32)->Result<u32> {
        ensure!(step>0 && step<=65535,"invalid integration step");
        let ticks=self.exposure_microseconds.max(step).div_ceil(step).min(65535);
        ensure!(ticks*step==self.exposure_microseconds,"dark exposure would differ from selected image after native quantization/clamping");
        Ok(ticks)
    }
}

/// Explicit diagnostic application to one selected image. Temperature/age
/// validity is deliberately not inferred from an equality of ISO/exposure.
pub fn apply_dark_files(meta_path:&std::path::Path,dark_meta_path:&std::path::Path,
    output:&std::path::Path)->Result<Value> {
    use std::{fs,io::Write,path::Path};
    use sha2::{Sha256,Digest};
    let read_meta=|path:&Path|->Result<Value>{
        ensure!(fs::metadata(path)?.len()<1024*1024,"oversized frame metadata");
        Ok(serde_json::from_slice(&fs::read(path)?)?)
    };
    let mut meta=read_meta(meta_path)?;let dark_meta=read_meta(dark_meta_path)?;
    let request=H25DarkRequest::from_metadata(&meta)?;
    let dark_request=H25DarkRequest::from_metadata(&dark_meta)?;
    ensure!(dark_meta["frame_kind"]=="dark","explicitly acquired dark frame required");
    ensure!(request.serial==dark_request.serial && request.guid==dark_request.guid
        && request.iso==dark_request.iso && request.exposure_microseconds==dark_request.exposure_microseconds,
        "dark identity/ISO/actual integration differs from selected image");
    let gain=meta["camera_status"]["registers"]["gain_word"].as_u64().context("image hardware gain readback missing")?;
    let dark_gain=dark_meta["camera_status"]["registers"]["gain_word"].as_u64().context("dark hardware gain readback missing")?;
    ensure!(gain==dark_gain,"dark hardware gain readback differs");
    ensure!(dark_meta["dark_reference"]["reference_sensor_sha256"]==request.reference_sensor_sha256,
        "dark was requested for a different sensor frame");
    let read_sensor=|path:&Path,m:&Value|->Result<(Vec<u16>,String)>{
        let name=m["raw_file"].as_str().context("frame raw_file missing")?;
        let path=path.parent().context("metadata parent missing")?.join(name);
        ensure!(fs::metadata(&path)?.len()==4134*5488*2,"sensor file is not complete H25 geometry");
        let b=fs::read(path)?;let hash=format!("{:x}",Sha256::digest(&b));
        ensure!(m["sensor_sha256"].as_str()==Some(hash.as_str()),"sensor SHA differs from frame metadata");
        Ok((b.chunks_exact(2).map(|p|u16::from_le_bytes([p[0],p[1]])).collect(),hash))
    };
    let (mut current,current_hash)=read_sensor(meta_path,&meta)?;
    let (dark,dark_hash)=read_sensor(dark_meta_path,&dark_meta)?;
    let report=apply_h25_black(&mut current,&dark,H25BlackConfig {sensor_format:H25_SENSOR_FORMAT,
        width:4134,height:5488,active:[26,21,4096,5456],flag_24:0,flag_25:0})?;
    let mut hash=Sha256::new();for pixel in &current {hash.update(pixel.to_le_bytes());}
    let corrected_hash=format!("{:x}",hash.finalize());
    let correction=json!({"method":"C1 H25 matched-dark integer branch; explicitly selected diagnostic pair",
        "original_sensor_sha256":current_hash,"dark_sensor_sha256":dark_hash,"corrected_sensor_sha256":corrected_hash,
        "reference_meta":fs::canonicalize(meta_path)?,"dark_meta":fs::canonicalize(dark_meta_path)?,
        "serial":request.serial,"guid":request.guid,"iso":request.iso,"exposure_microseconds":request.exposure_microseconds,
        "sensor_format":H25_SENSOR_FORMAT,"active":[26,21,4096,5456],"flag24":0,"flag25":0,
        "corrected_pixels":report.corrected_pixels,"row_delta_min":report.row_offsets.iter().min(),"row_delta_max":report.row_offsets.iter().max(),
        "temperature_compatibility":"unknown","time_age_compatibility":"unknown","automatic_cache_compatibility_established":false,
        "capture_one_complete_pipeline_equivalence":false});
    // Frame profiles must retain their original meaning after moving metadata.
    for key in ["calibration_profile","calibration_fullblob"] {
        if let Some(path)=meta[key].as_str() {
            let p=Path::new(path);if p.is_relative() {meta[key]=json!(fs::canonicalize(meta_path.parent().unwrap().join(p))?);}
        }
    }
    meta["raw_file"]=json!("sensor-black-u16le.bin");meta["sensor_sha256"]=json!(corrected_hash);
    meta["factory_black_corrected"]=json!(true);meta["raw_black_domain"]=json!("h25-native-matched-dark-subtracted");
    meta["black_correction"]=json!(false);meta["matched_dark_correction"]=correction.clone();
    fs::create_dir(output).context("output must be a new directory with an existing parent")?;
    let mut raw=fs::OpenOptions::new().write(true).create_new(true).open(output.join("sensor-black-u16le.bin"))?;
    // Keep writes bounded without a second full-size sensor byte buffer.
    for row in current.chunks(4134) {let bytes:Vec<u8>=row.iter().flat_map(|v|v.to_le_bytes()).collect();raw.write_all(&bytes)?;}
    raw.sync_all()?;
    let mut out=fs::OpenOptions::new().write(true).create_new(true).open(output.join("meta.json"))?;
    out.write_all(&serde_json::to_vec_pretty(&meta)?)?;out.sync_all()?;
    Ok(json!({"event":"dark-correction-complete","output":output,"meta":output.join("meta.json"),"report":correction}))
}

/// This is IIQ tag 0x103 (sensor/readout format), not model ID 0x300.
pub const H25_SENSOR_FORMAT: u32 = 0x0220_00ce;
const WINDOW_ROWS: usize = 99;
const EDGE_COLUMNS: usize = 6;
const DENOMINATOR: i32 = (WINDOW_ROWS * EDGE_COLUMNS) as i32;

#[derive(Debug, Clone, Copy)]
pub struct H25BlackConfig {
    pub sensor_format: u32,
    pub width: usize,
    pub height: usize,
    /// Original sensor coordinates [left, top, active width, active height].
    pub active: [usize; 4],
    /// Original black configuration byte +0x24: 0 matched-dark, 1 current-edge.
    pub flag_24: u8,
    /// Original byte +0x25. Q14 scaling is rejected until its source is known.
    pub flag_25: u8,
}
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct BlackReport {
    /// Amount subtracted in addition to the dark pixel (matched mode), or the
    /// complete current-edge mean subtracted in current-edge-only mode.
    pub row_offsets: Vec<i32>,
    pub corrected_pixels: usize,
}

/// Apply the evidenced 0x022000ce branch (0x10269880 -> 0x10269540).
///
/// All validation precedes mutation. Both buffers must be complete, unpacked
/// u16 sensor arrays from the same geometry and numeric domain. Cache matching
/// by SN, ISO, integration, temperature and time is the caller's responsibility;
/// this mathematical interface cannot establish acquisition compatibility.
/// Samples outside the original active rectangle remain unchanged.
pub fn apply_h25_black(current: &mut [u16], dark: &[u16], cfg: H25BlackConfig) -> Result<BlackReport> {
    ensure!(cfg.sensor_format == H25_SENSOR_FORMAT, "unsupported black-calibration sensor format {:#x}", cfg.sensor_format);
    ensure!(cfg.flag_24 <= 1 && cfg.flag_25 == 0, "unverified black-calibration flags/Q14 scaling");
    ensure!(cfg.width > 0 && cfg.height > 0 && cfg.width <= u16::MAX as usize && cfg.height <= u16::MAX as usize, "invalid sensor geometry");
    let pixels = cfg.width.checked_mul(cfg.height).context("sensor geometry overflow")?;
    ensure!(current.len() == pixels && dark.len() == pixels, "black-calibration buffers must cover the complete sensor");
    let [left, top, aw, ah] = cfg.active;
    let right = left.checked_add(aw).context("active horizontal overflow")?;
    let bottom = top.checked_add(ah).context("active vertical overflow")?;
    ensure!(left >= 14 && top >= 1 && aw > 0 && aw % 2 == 0 && ah > 0 && right <= cfg.width && bottom <= cfg.height, "invalid or unverified active geometry");
    // The original initializes 99 rows starting at top-1, even if the active
    // area is shorter. Keep this exact boundary; do not silently shrink it.
    ensure!(top.checked_add(WINDOW_ROWS - 1).context("edge window overflow")? <= cfg.height, "sensor lacks the original 99-row initialization window");
    let edge_x = left - 14;
    ensure!(edge_x + EDGE_COLUMNS <= left, "optical-black window overlaps active samples");
    let edge_sum = |frame: &[u16], y: usize| -> i32 {
        frame[y * cfg.width + edge_x..y * cfg.width + edge_x + EDGE_COLUMNS]
            .iter().map(|&v| i32::from(v)).sum()
    };
    let mut ring_current = [0i32; WINDOW_ROWS];
    let mut ring_dark = [0i32; WINDOW_ROWS];
    for slot in 0..WINDOW_ROWS {
        let y = top - 1 + slot;
        ring_current[slot] = edge_sum(current, y);
        ring_dark[slot] = edge_sum(dark, y);
    }
    let mut sum_current: i32 = ring_current.iter().sum();
    let mut sum_dark: i32 = ring_dark.iter().sum();
    let mut slot = 0;
    let mut offsets = Vec::with_capacity(ah);
    for y in top..bottom {
        // Native helper uses absolute y>49 and y<bottom-51. Written this way
        // to preserve the signed comparison without usize underflow.
        if y > 49 && y + 51 < bottom {
            let next_y = y + 49;
            let c = edge_sum(current, next_y);
            let d = edge_sum(dark, next_y);
            sum_current += c - ring_current[slot];
            sum_dark += d - ring_dark[slot];
            ring_current[slot] = c;
            ring_dark[slot] = d;
            slot = (slot + 1) % WINDOW_ROWS;
        }
        // Divide each positive sum separately, preserving original integer
        // rounding; (sum_current-sum_dark)/594 is not equivalent.
        let mean_current = sum_current / DENOMINATOR;
        let offset = if cfg.flag_24 == 0 {
            mean_current - sum_dark / DENOMINATOR
        } else {
            mean_current
        };
        offsets.push(offset);
        for x in left..right {
            let at = y * cfg.width + x;
            let dark_value = if cfg.flag_24 == 0 { i32::from(dark[at]) } else { 0 };
            current[at] = (i32::from(current[at]) - dark_value - offset)
                .clamp(0, u16::MAX as i32) as u16;
        }
    }
    Ok(BlackReport { row_offsets: offsets, corrected_pixels: aw * ah })
}

#[cfg(test)]
mod tests {
    use super::*;
    use sha2::{Digest, Sha256};
    fn reference_meta()->Value {
        json!({"model_id":80,"raw_width":4134,"raw_height":5488,"cfa":"GBRG","serial":"CC001193",
            "guid":"00e05800008404a9","iso":50,"sensor_sha256":"a".repeat(64),"factory_black_corrected":false,
            "camera_status":{"exposure_microseconds":1_000_000,"registers":{"gain_word":1}}})
    }
    #[test]
    fn dark_setup_quantizes_like_native_and_rejects_unmatched_exposure() {
        let request=H25DarkRequest::from_metadata(&reference_meta()).unwrap();
        assert_eq!(request.integration_ticks(1000).unwrap(),1000);
        assert_eq!(request.integration_ticks(500).unwrap(),2000);
        assert!(request.integration_ticks(0).is_err());assert!(request.integration_ticks(333).is_err());
        assert!(request.integration_ticks(1).is_err(),"native clamp would produce a different exposure");
        for (key,value) in [("model_id",json!(66)),("cfa",json!("RGGB")),("factory_black_corrected",json!(true)),("factory_static_corrected",json!(true)),("factory_defects_corrected",json!(true))] {
            let mut meta=reference_meta();meta[key]=value;assert!(H25DarkRequest::from_metadata(&meta).is_err());
        }
    }
    #[test]
    fn explicit_dark_file_pair_rejects_identity_exposure_and_gain_before_raw_io() {
        let root=std::env::temp_dir().join(format!("phaseone-dark-pair-{}",std::process::id()));
        let _=std::fs::remove_dir_all(&root);std::fs::create_dir(&root).unwrap();
        let original=reference_meta();let meta=root.join("image.json");let dark_path=root.join("dark.json");
        std::fs::write(&meta,serde_json::to_vec(&original).unwrap()).unwrap();
        for (key,value) in [("serial",json!("CC001454")),("guid",json!("0011223344556677")),("iso",json!(100))] {
            let mut dark=original.clone();dark["frame_kind"]=json!("dark");dark[key]=value;
            std::fs::write(&dark_path,serde_json::to_vec(&dark).unwrap()).unwrap();
            let error=apply_dark_files(&meta,&dark_path,&root.join("output")).unwrap_err().to_string();
            assert!(error.contains("identity/ISO/actual integration"),"{error}");
        }
        let mut dark=original.clone();dark["frame_kind"]=json!("dark");dark["camera_status"]["registers"]["gain_word"]=json!(0);
        std::fs::write(&dark_path,serde_json::to_vec(&dark).unwrap()).unwrap();
        assert!(apply_dark_files(&meta,&dark_path,&root.join("output")).unwrap_err().to_string().contains("hardware gain"));
        dark["camera_status"]["registers"]["gain_word"]=json!(1);dark["camera_status"]["exposure_microseconds"]=json!(999_000);
        std::fs::write(&dark_path,serde_json::to_vec(&dark).unwrap()).unwrap();
        assert!(apply_dark_files(&meta,&dark_path,&root.join("output")).unwrap_err().to_string().contains("actual integration"));
        assert!(!root.join("output").exists());let _=std::fs::remove_dir_all(root);
    }
    fn config(top: usize, ah: usize, flag_24: u8) -> H25BlackConfig {
        H25BlackConfig {sensor_format:H25_SENSOR_FORMAT, width:64, height:300,
            active:[26,top,32,ah],flag_24,flag_25:0}
    }
    /// Synthetic scene construction is shared with verify_native_math.py;
    /// expected hashes come from original x86 execution, not this algorithm.
    fn inputs() -> (Vec<u16>, Vec<u16>) {
        let mut current=Vec::new();let mut dark=Vec::new();
        for y in 0..300 {for x in 0..64 {
            let mut d=1000+y*3+(x%7)*5;
            let mut c=d+2000+(y%9)*17+(x*13)%500;
            if (12..18).contains(&x){c=d+200+y*2+(x*y)%19;}
            if x>=26 && (x+y)%29==0 {c=0;}
            if x>=26 && (x+y)%31==0 {c=65535;d=0;}
            current.push(c as u16);dark.push(d as u16);
        }}
        (current,dark)
    }
    fn hash(frame:&[u16])->String {
        let mut h=Sha256::new();for p in frame {h.update(p.to_le_bytes());}format!("{:x}",h.finalize())
    }
    #[test]
    fn exact_integer_division_and_active_only_mutation() {
        let cfg=config(21,160,0);let (mut current,mut dark)=inputs();
        // Current sum is 594*1001-1; dark sum is 594*1001. Separate
        // integer means differ by -1; dividing their sum difference gives 0.
        for y in 0..300 {for x in 12..18 {current[y*64+x]=1001;dark[y*64+x]=1001;}}
        current[20*64+12]=1000;
        let before=current.clone();let report=apply_h25_black(&mut current,&dark,cfg).unwrap();
        assert_eq!(report.row_offsets[0],-1);assert_eq!(*report.row_offsets.last().unwrap(),0);assert_eq!(report.corrected_pixels,5120);
        assert_eq!(&current[..21*64],&before[..21*64]);
        assert_eq!(&current[181*64..],&before[181*64..]);
        for y in 21..181 {assert_eq!(&current[y*64..y*64+26],&before[y*64..y*64+26]);assert_eq!(&current[y*64+58..(y+1)*64],&before[y*64+58..(y+1)*64]);}
        assert!(current[21*64+26..181*64].contains(&0));
        assert_eq!(current[21*64+41],65535);
    }
    #[test]
    fn invalid_inputs_and_unverified_flags_fail_without_mutation() {
        let (original,dark)=inputs();let cfg=config(21,160,0);
        let mut cases=vec![H25BlackConfig{sensor_format:80,..cfg},H25BlackConfig{flag_25:1,..cfg},H25BlackConfig{flag_24:2,..cfg}];
        for active in [[26,0,32,160],[13,21,32,160],[26,21,33,160],[26,21,40,160],[26,280,32,20],[26,21,32,280]] {cases.push(H25BlackConfig{active,..cfg});}
        for bad in cases {let mut c=original.clone();assert!(apply_h25_black(&mut c,&dark,bad).is_err());assert_eq!(c,original);}
        let mut c=original.clone();assert!(apply_h25_black(&mut c,&dark[..dark.len()-1],cfg).is_err());assert_eq!(c,original);
    }
    #[test]
    fn all_sensor_samples_match_original_x86_native_oracles() {
        // Original 0x1026a8d0 dispatch, 0x10269880 worker and 0x10269540 row
        // function executed in Unicorn; only the cookie checker returns early.
        // See native-math-verification.json and verify_native_math.py.
        let cases=[
            (21,160,0,"88396b80f82c97ba69e53d4a37655d076c5e129a232836971e80d04b03966058"),
            (70,160,0,"e396f75bc743e1b79caa5b3c3b57e3901d6557c544067170ea1cc4b175c6ab64"),
            (21,160,1,"106a5b0600a2b5562684eb859d5b8d2bf1ede71638d71508a2fe17d62a598cac"),
            (21,90,0,"50cab4596e12a72651a0831274114566dea7649f8897e857e11442c74ea1416f"),
        ];
        for (top,ah,flag,want) in cases {
            let (mut current,dark)=inputs();
            assert_eq!(hash(&current),"07837823fdb2a8c0566f0675ad46b331897a7ca236fd4799cdfd4241fb90e993");
            assert_eq!(hash(&dark),"1a0956fff5d60c210fa1ec8641a35f924cd43d6afbba18ad629ac9d7d7bf82cf");
            apply_h25_black(&mut current,&dark,config(top,ah,flag)).unwrap();
            assert_eq!(hash(&current),want,"top={top} height={ah} flag24={flag}");
        }
    }
}
