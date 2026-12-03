//! TS1F R414 board discovery. Kernel drivers own GPIO, charging and panel timing.
use anyhow::{ensure, Context, Result};
use serde_json::{json, Value};
use std::{collections::BTreeMap, fs, path::{Path, PathBuf}};

fn text(path: impl AsRef<Path>) -> Option<String> {
    fs::read_to_string(path).ok().map(|s| s.trim_matches(['\0', '\n', '\r']).to_owned())
}
fn directories(path: &Path) -> Vec<PathBuf> {
    fs::read_dir(path).map(|entries| entries.filter_map(|e| e.ok().map(|e| e.path())).collect()).unwrap_or_default()
}
#[cfg(target_os="linux")]
fn chip_details(path: &Path) -> Option<(String,u32)> {
    use std::os::fd::AsRawFd;
    #[repr(C)]
    struct ChipInfo { name: [u8;32], label: [u8;32], lines: u32 }
    let file=fs::File::open(path).ok()?;
    let mut info=ChipInfo{name:[0;32],label:[0;32],lines:0};
    // GPIO_GET_CHIPINFO_IOCTL reads metadata and never requests a GPIO line.
    if unsafe {libc::ioctl(file.as_raw_fd(),0x8044b401u32 as _,&mut info)}<0 {return None}
    let end=info.label.iter().position(|b|*b==0).unwrap_or(info.label.len());
    Some((String::from_utf8_lossy(&info.label[..end]).into_owned(),info.lines))
}
#[cfg(not(target_os="linux"))]
fn chip_details(_path: &Path) -> Option<(String,u32)> { None }
pub fn status(root: &Path) -> Value {
    let model = text(root.join("proc/device-tree/model"));
    let compatible = text(root.join("proc/device-tree/compatible"));
    let gpio: Vec<_> = directories(&root.join("sys/bus/gpio/devices")).iter()
        .filter_map(|path| {
            let name=path.file_name()?.to_str()?;
            let info=chip_details(&root.join("dev").join(name));
            Some(json!({"device":name,"label":info.as_ref().map(|i|i.0.clone()),
                "lines":info.map(|i|i.1)}))
        }).collect();
    let power: Vec<_> = directories(&root.join("sys/class/power_supply")).iter().map(|path| {
        let fields: BTreeMap<_, _> = text(path.join("uevent")).unwrap_or_default().lines()
            .filter_map(|line|line.split_once('=').map(|(k,v)|(k.to_owned(),v.to_owned()))).collect();
        json!({"device":path.file_name().and_then(|s|s.to_str()),"values":fields})
    }).collect();
    let backlights: Vec<_> = directories(&root.join("sys/class/backlight")).iter().map(|path|
        json!({"device":path.file_name().and_then(|s|s.to_str()),
            "brightness":text(path.join("brightness")),"maximum":text(path.join("max_brightness"))})).collect();
    let pci: Vec<_> = directories(&root.join("sys/bus/pci/devices")).iter().filter_map(|path|{
        let class=text(path.join("class"))?;
        if !class.starts_with("0x0c00"){return None}
        Some(json!({"slot":path.file_name()?.to_str()?,"vendor":text(path.join("vendor")),
            "device":text(path.join("device")),"driver":fs::read_link(path.join("driver")).ok().and_then(|p|p.file_name().map(|s|s.to_string_lossy().into_owned()))}))
    }).collect();
    json!({"event":"board-status","board_profile":"ts1f-r414","model":model,"compatible":compatible,
        "gpio_controllers":gpio,"firewire_controllers":pci,"power_supplies":power,"backlights":backlights,
        "panel":{"model":"ATK-MD0550-10801920 HX8399-C","native":[1080,1920],"ui":[1920,1080],"touch":"GT911 I2C1"},
        "signals":{"lcd_enable":{"bank":3,"offset":4},"touch_reset":{"bank":3,"offset":2},
          "touch_irq":{"bank":3,"offset":5},"lcd_reset_1v8":{"bank":3,"offset":27},
          "firewire_enable_1v8":{"bank":3,"offset":23},"firewire_pg_input":{"bank":3,"offset":22},
          "buzzer_1v8":{"bank":3,"offset":24},"pd_pg_n_input":{"bank":3,"offset":17},
          "charger_irq_input":{"bank":3,"offset":28}},
        "capabilities":{"battery_per_pack_telemetry":false,"battery_temperature":false,
          "firewire_voltage_adc":false,"precise_battery_soc":false},
        "constraints":{"charger_total_limit_ma":1000,"battery_cells_series":3,
          "gpio_c6_d4_level_compatibility":"requires hardware verification",
          "sd_3v3_rail":"also powers status pullups and PD I2C isolator"}})
}
pub fn set_backlight(root: &Path, device: &str, percent: u32) -> Result<()> {
    ensure!(percent<=100,"brightness must be 0..100");
    ensure!(!device.is_empty()&&device.bytes().all(|b|b.is_ascii_alphanumeric()||b"_-.".contains(&b))
        && device!="."&&device!="..","invalid backlight device");
    let model=text(root.join("proc/device-tree/compatible")).unwrap_or_default();
    ensure!(model.contains("rockchip,rk3566"),"backlight control requires verified RK3566 platform");
    let base=root.join("sys/class/backlight").join(device);
    let maximum: u64=text(base.join("max_brightness")).context("backlight driver unavailable")?.parse()?;
    ensure!(maximum>0&&maximum<=u32::MAX as u64,"invalid driver brightness range");
    fs::write(base.join("brightness"),((maximum*u64::from(percent)+50)/100).to_string())?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn backlight_checks_platform_device_and_range_before_writing() {
        let root=std::env::temp_dir().join(format!("phaseone-board-{}",std::process::id()));
        let light=root.join("sys/class/backlight/panel");
        fs::create_dir_all(&light).unwrap();
        fs::create_dir_all(root.join("proc/device-tree")).unwrap();
        fs::write(light.join("max_brightness"),"200").unwrap();
        fs::write(light.join("brightness"),"30").unwrap();
        assert!(set_backlight(&root,"panel",50).is_err());
        fs::write(root.join("proc/device-tree/compatible"),b"lckfb,tspi-v10\0rockchip,rk3566\0").unwrap();
        assert!(set_backlight(&root,"../panel",50).is_err());
        assert!(set_backlight(&root,"panel",101).is_err());
        assert_eq!(text(light.join("brightness")).unwrap(),"30");
        set_backlight(&root,"panel",50).unwrap();
        assert_eq!(text(light.join("brightness")).unwrap(),"100");
        fs::remove_dir_all(root).unwrap();
    }
}
