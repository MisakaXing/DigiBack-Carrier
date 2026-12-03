//! Linux SG_IO identity-property query for an already verified Leaf SBP2 node.
//! The caller establishes exact vendor/product and FireWire sysfs ancestry.
use crate::leaf_protocol::{self,IdentityProperty,LeafIdentity};
use anyhow::{ensure,Context,Result};
use std::path::Path;

#[cfg(target_os="linux")]
pub fn read_identity(path:&Path)->Result<LeafIdentity> {
    use std::{ffi::CStr,os::fd::AsRawFd};
    use std::os::raw::{c_char,c_int,c_uint};
    extern "C" {
        fn p1_leaf_identity_property(fd:c_int,property:c_uint,reply:*mut u8,error:*mut c_char,capacity:usize)->c_int;
    }
    let file=std::fs::OpenOptions::new().read(true).write(true).open(path)
        .with_context(||format!("open verified Leaf SCSI node {}",path.display()))?;
    ensure!(unsafe{libc::flock(file.as_raw_fd(),libc::LOCK_EX|libc::LOCK_NB)}==0,
        "Leaf identity query already in progress");
    let mut values=Vec::new();
    for property in IdentityProperty::COMMON {
        let index=match property {
            IdentityProperty::CameraType=>0,
            IdentityProperty::SerialRevision=>1,
            IdentityProperty::CameraBodySerial=>2,
        };
        let mut response=[0u8;64];let mut error=[0 as c_char;512];
        let rc=unsafe{p1_leaf_identity_property(file.as_raw_fd(),index,response.as_mut_ptr(),error.as_mut_ptr(),error.len())};
        ensure!(rc==0,"{}",unsafe{CStr::from_ptr(error.as_ptr())}.to_string_lossy());
        values.push((property,leaf_protocol::parse_property_response(&response)?));
    }
    // The original common query requests only type and revision. Body serial
    // stays absent unless separately available; do not send unnecessary queries.
    leaf_protocol::identity_from_properties(&values)
}

#[cfg(not(target_os="linux"))]
pub fn read_identity(_path:&Path)->Result<LeafIdentity> {
    anyhow::bail!("Leaf SG_IO identity queries require Linux")
}
